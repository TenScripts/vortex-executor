// Real-game bridge for VxDll.dll.  Every read uses ReadProcessMemory on our own
// process; the kernel validates the range, so a bad pointer or a freed region
// can never crash Vortex and no __try is needed in the hot path.

#define _WIN32_WINNT 0x0A00
#define NOMINMAX
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <utility>
#include <algorithm>

#include "vx_bridge.h"
#include "../common/vx_probe.h"
#include "../common/vx_ipc.h"

namespace vxb {
namespace {

// Static data for Vortex 0.12.0, RVAs from the image base.
const uintptr_t kClusterRva     = 0x59c2000;  // instance-name strings
const size_t    kClusterSize    = 0x600;
const uintptr_t kGuardStrRva    = 0x7a128c0;  // "instance access requires an active engine entry"
const uintptr_t kLuaNewstateRva = 0x5322f90;
const uintptr_t kLuaResumeRva   = 0x5326330;
const size_t    kGlobalStateSize = 0x6f8;

// Luau 0.665 lua_State (VM/src/lstate.h): CommonHeader is 3 bytes, so
// +0x00 tt, +0x03 status, +0x08 top, +0x10 base, +0x18 global, +0x20 ci,
// +0x28 stack_last, +0x30 stack, +0x38 end_ci, +0x40 base_ci,
// +0x48 stacksize, +0x50 nCcalls, +0x58 gt.
// Layout 2 is the older form with a `next` pointer first: every field +8.
const size_t kHdrBytes = 0x88;
const int kThreadTag = 9;  // LUA_TTHREAD
const size_t kBudgetMs = 60000;
const size_t kChunk = 64 * 1024;
const size_t kMaxEvidence = 48000;

std::string hex_ptr(const void* p) {
    char b[24];
    std::snprintf(b, sizeof(b), "0x%llx",
                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p)));
    return b;
}

std::string hex_u64(unsigned long long v) {
    char b[24];
    std::snprintf(b, sizeof(b), "0x%llx", v);
    return b;
}

size_t module_size(HMODULE mod) {
    if (!mod) return 0;
    __try {
        const unsigned char* base = reinterpret_cast<const unsigned char*>(mod);
        const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
        const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
        return nt->OptionalHeader.SizeOfImage;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool read_mem(const void* addr, void* out, size_t n) {
    if (!addr || !out || n == 0) return false;
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), addr, out, n, &got)) return false;
    return got == n;
}

std::string read_cstr_probed(uintptr_t addr, size_t max) {
    char buf[96];
    size_t n = max < sizeof(buf) - 1 ? max : sizeof(buf) - 1;
    if (!read_mem(reinterpret_cast<const void*>(addr), buf, n)) return std::string();
    buf[n] = 0;
    size_t len = 0;
    while (len < n && buf[len] >= 0x20 && buf[len] <= 0x7e) ++len;
    return std::string(buf, len);
}

std::string hex_dump(uintptr_t addr, size_t n) {
    unsigned char raw[64];
    if (!read_mem(reinterpret_cast<const void*>(addr), raw, n)) return "(unreadable)";
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        char h[4];
        std::snprintf(h, sizeof(h), "%02x", raw[i]);
        s += h;
        if (i % 16 == 15 && i + 1 < n) s += "\n  bytes=";
        else if (i + 1 < n) s += " ";
    }
    return s;
}

struct Region {
    uintptr_t base = 0;
    size_t size = 0;
    DWORD type = 0;
    DWORD prot = 0;
    int bucket = 0;  // 0 = private writable heap, 1 = image writable .data
    size_t candidates = 0;
    size_t name_refs = 0;
};

struct Counters {
    size_t total = 0, committed = 0, private_rw = 0, image_rw = 0;
    size_t mapped = 0, readonly = 0, guard = 0, reserved = 0, exec_only = 0, other = 0;
};

bool writable_prot(DWORD p) {
    return (p & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY)) != 0;
}

void collect_regions(uintptr_t mb, size_t msz, std::vector<Region>& out, Counters& c) {
    unsigned char* cur = nullptr;
    MEMORY_BASIC_INFORMATION mbi;
    while (VirtualQuery(cur, &mbi, sizeof(mbi)) != 0) {
        uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        size_t size = mbi.RegionSize ? mbi.RegionSize : 0x1000;
        ++c.total;
        if (mbi.State == MEM_COMMIT) {
            ++c.committed;
            DWORD prot = mbi.Protect;
            bool w = writable_prot(prot);
            if (prot & (PAGE_GUARD | PAGE_NOACCESS)) ++c.guard;
            else if (mbi.Type == MEM_MAPPED) ++c.mapped;
            else if (!w) {
                if (prot & (PAGE_EXECUTE | PAGE_EXECUTE_READ)) ++c.exec_only;
                else ++c.readonly;
            } else {
                Region r;
                r.base = base; r.size = size; r.type = mbi.Type; r.prot = prot;
                if (base >= mb && base < mb + msz) { r.bucket = 1; out.push_back(r); ++c.image_rw; }
                else if (mbi.Type == MEM_PRIVATE) { r.bucket = 0; out.push_back(r); ++c.private_rw; }
                else ++c.other;
            }
        } else {
            ++c.reserved;
        }
        unsigned char* next = reinterpret_cast<unsigned char*>(base + size);
        if (next <= cur) break;
        cur = next;
    }
    std::sort(out.begin(), out.end(), [](const Region& a, const Region& b) {
        if (a.bucket != b.bucket) return a.bucket < b.bucket;
        return a.size > b.size;
    });
}

// Score bits: 1 tt==thread, 2 status<=6, 4 global readable,
// 8 ci in [base_ci,end_ci), 16 stack/top sane, 32 frealloc in module.
struct LuaProbe {
    int score = 0, conf = 0, layout = 1;
    unsigned char tt = 0xff, status = 0xff;
    uintptr_t g = 0, ci = 0, base_ci = 0, end_ci = 0, stack = 0, top = 0, stack_last = 0;
    bool frealloc_in_module = false, selfref = false, strong = false;
    uintptr_t selfref_off = 0;
};

int bits(int v) { int n = 0; while (v) { n += v & 1; v >>= 1; } return n; }

LuaProbe probe_layout(uintptr_t cand, int layout, uintptr_t mb, size_t msz) {
    LuaProbe p;
    p.layout = layout;
    const size_t s = (layout == 1) ? 0 : 8;
    unsigned char hdr[kHdrBytes];
    if (!read_mem(reinterpret_cast<const void*>(cand), hdr, sizeof(hdr))) return p;

    p.tt = hdr[s + 0x00];
    p.status = hdr[s + 0x03];
    std::memcpy(&p.top, hdr + s + 0x08, 8);
    std::memcpy(&p.g, hdr + s + 0x18, 8);
    std::memcpy(&p.ci, hdr + s + 0x20, 8);
    std::memcpy(&p.stack_last, hdr + s + 0x28, 8);
    std::memcpy(&p.stack, hdr + s + 0x30, 8);
    std::memcpy(&p.end_ci, hdr + s + 0x38, 8);
    std::memcpy(&p.base_ci, hdr + s + 0x40, 8);
    int32_t stacksize = 0;
    std::memcpy(&stacksize, hdr + s + 0x48, 4);

    if (p.tt == kThreadTag) p.score |= 1;
    if (p.status <= 6) p.score |= 2;

    if (p.g) {
        unsigned char gb[0x20];
        if (read_mem(reinterpret_cast<const void*>(p.g), gb, sizeof(gb))) {
            p.score |= 4;
            uint32_t nuse = 0;
            uintptr_t frealloc = 0;
            std::memcpy(&nuse, gb + 0x08, 4);
            std::memcpy(&frealloc, gb + 0x10, 8);
            if (frealloc >= mb && frealloc < mb + msz && nuse > 0 && nuse < 1000000) {
                p.score |= 32;
                p.frealloc_in_module = true;
            }
        }
    }
    if (p.base_ci && p.end_ci && p.ci >= p.base_ci && p.ci < p.end_ci &&
        (p.base_ci & 7) == 0 && (p.end_ci & 7) == 0 && (p.end_ci - p.base_ci) < 0x100000)
        p.score |= 8;
    if (p.stack && p.stack_last >= p.stack && p.top >= p.stack && p.top <= p.stack_last + 0x100 &&
        stacksize > 0 && stacksize < 1000000 &&
        (p.stack_last - p.stack) <= static_cast<size_t>(stacksize) * 16 + 0x100)
        p.score |= 16;

    bool core = (p.score & 4) && (p.score & 8) && (p.score & 16);
    p.strong = core && (p.tt == kThreadTag);
    if (core && p.g) {
        unsigned char gb[kGlobalStateSize];
        if (read_mem(reinterpret_cast<const void*>(p.g), gb, sizeof(gb))) {
            for (size_t off = 0; off + 8 <= sizeof(gb); off += 8) {
                uintptr_t v = 0;
                std::memcpy(&v, gb + off, 8);
                if (v == cand) { p.selfref = true; p.selfref_off = off; break; }
            }
        }
    }
    if (p.strong || core) {
        p.conf = 40 + 10 * bits(p.score) + (p.selfref ? 20 : 0) + (p.frealloc_in_module ? 5 : 0);
        if (p.conf > 95) p.conf = 95;
    }
    return p;
}

LuaProbe probe_lua_state(uintptr_t cand, uintptr_t mb, size_t msz) {
    LuaProbe a = probe_layout(cand, 1, mb, msz);
    LuaProbe b = probe_layout(cand, 2, mb, msz);
    if (b.conf > a.conf || (b.strong && !a.strong)) return b;
    return a;
}

std::string probe_reason(const LuaProbe& p) {
    if (p.score == 0) return "unreadable";
    std::string s;
    if (!(p.score & 4)) s += "global_state_unreadable ";
    if (!(p.score & 8)) s += "ci_outside_base_ci ";
    if (!(p.score & 16)) s += "stack_top_inconsistent ";
    if (!(p.score & 1)) s += "tt_not_thread(" + hex_u64(p.tt) + ") ";
    if (!(p.score & 2)) s += "status_out_of_range(" + hex_u64(p.status) + ") ";
    if (!(p.score & 32)) s += "frealloc_not_in_module ";
    if (s.empty()) s = "ok";
    return s;
}

const char* kInstanceNames[] = {
    "DataModel", "Players", "Workspace", "Humanoid", "Character", "WalkSpeed",
    "LocalPlayer", "Part", "Model", "Folder", "Camera", "BasePart", "Player",
    "Backpack", "Tool", "Sound", "Lighting", "Teams", "ReplicatedStorage",
    "StarterGui", "StarterPack", "StarterPlayer", "Debris", "RunService",
    "UserInputService", "TweenService", "HttpService", "GuiService", "ScreenGui",
    nullptr
};

bool is_known_name(const std::string& s) {
    if (s.empty()) return false;
    for (int i = 0; kInstanceNames[i]; ++i) if (s == kInstanceNames[i]) return true;
    return false;
}

struct NameRef { uintptr_t loc = 0, target = 0; std::string name; };
struct Anchor { uintptr_t loc = 0, target = 0; const char* near_sym = ""; };

void progress(const std::string& text) {
    const std::wstring dir = vxipc::dir_for_pid(GetCurrentProcessId());
    vxipc::ensure_dir(dir);
    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"diag.progress"), text);
}

}  // namespace

ScanResult scan() {
    ScanResult r;
    HMODULE mod = GetModuleHandleW(nullptr);
    r.module_base = mod;
    r.module_size = module_size(mod);
    if (!mod || r.module_size == 0) {
        r.reason = "host module not readable";
        r.evidence = "module_base=" + hex_ptr(r.module_base) + "\n";
        return r;
    }

    progress("phase: enumerate regions\n");

    const uintptr_t mb = reinterpret_cast<uintptr_t>(mod);
    const size_t msz = r.module_size;
    const uintptr_t cluster_base = mb + kClusterRva;
    const uintptr_t cluster_end = cluster_base + kClusterSize;
    const uintptr_t guard_str = mb + kGuardStrRva;
    const ULONGLONG start_tick = GetTickCount64();
    const ULONGLONG deadline = start_tick + kBudgetMs;
    auto time_left = [&]() -> bool { return GetTickCount64() < deadline; };

    std::vector<Region> regions;
    Counters c;
    collect_regions(mb, msz, regions, c);

    size_t bytes_read = 0, words_checked = 0;
    bool timed_out = false;
    std::vector<unsigned char> buf(kChunk);

    // Pass 1: cheap anchors (code pointers near lua_newstate/lua_resume and
    // pointers into the instance-name string cluster or the guard string).
    progress("phase: pass 1 anchors\n");
    std::vector<Anchor> anchors;
    std::vector<NameRef> name_refs;
    size_t cluster_refs = 0, guard_refs = 0;

    for (size_t ri = 0; ri < regions.size() && time_left(); ++ri) {
        Region& rg = regions[ri];
        const size_t rsz = rg.size > (1u << 30) ? (1u << 30) : rg.size;
        for (size_t off = 0; off + 8 <= rsz && time_left(); off += kChunk) {
            size_t n = (std::min)(kChunk, rsz - off) & ~static_cast<size_t>(7);
            if (n < 8) break;
            if (!read_mem(reinterpret_cast<const void*>(rg.base + off), buf.data(), n)) continue;
            bytes_read += n;
            for (size_t i = 0; i + 8 <= n; i += 8) {
                uintptr_t v = 0;
                std::memcpy(&v, buf.data() + i, 8);
                if (!v) continue;
                ++words_checked;
                if (v >= mb + kLuaNewstateRva - 0x1000 && v <= mb + kLuaNewstateRva + 0x1000) {
                    if (anchors.size() < 20) anchors.push_back({ rg.base + off + i, v, "lua_newstate" });
                } else if (v >= mb + kLuaResumeRva - 0x1000 && v <= mb + kLuaResumeRva + 0x1000) {
                    if (anchors.size() < 20) anchors.push_back({ rg.base + off + i, v, "lua_resume" });
                } else if (v >= cluster_base && v < cluster_end) {
                    ++cluster_refs;
                    rg.name_refs++;
                    if (name_refs.size() < 400) name_refs.push_back({ rg.base + off + i, v, read_cstr_probed(v, 32) });
                } else if (v == guard_str) {
                    ++guard_refs;
                }
            }
        }
    }

    // Pass 2: lua_State candidates.  A cheap tag check rejects most pointers.
    progress("phase: pass 2 lua_State\n");
    struct Cand { uintptr_t addr; LuaProbe p; };
    std::vector<Cand> cands;
    std::vector<Cand> near_misses;
    size_t candidates_seen = 0, words2 = 0;

    std::vector<std::pair<uintptr_t, uintptr_t>> ranges;
    ranges.reserve(regions.size());
    for (const Region& rg : regions) ranges.push_back({ rg.base, rg.base + rg.size });
    std::sort(ranges.begin(), ranges.end());
    auto in_ranges = [&](uintptr_t v) -> bool {
        auto it = std::upper_bound(ranges.begin(), ranges.end(), v,
            [](uintptr_t val, const std::pair<uintptr_t, uintptr_t>& rg) { return val < rg.first; });
        if (it == ranges.begin()) return false;
        --it;
        return v >= it->first && v < it->second;
    };

    const size_t seen_bits = 20;
    std::vector<uintptr_t> seen(static_cast<size_t>(1) << seen_bits, 0);
    const uintptr_t seen_mask = (static_cast<uintptr_t>(1) << seen_bits) - 1;
    auto mark_seen = [&](uintptr_t v) -> bool {
        uintptr_t h = (v >> 3) & seen_mask;
        for (int k = 0; k < 8; ++k) {
            uintptr_t cur = seen[(h + k) & seen_mask];
            if (cur == v) return false;
            if (cur == 0) { seen[(h + k) & seen_mask] = v; return true; }
        }
        return false;
    };

    ULONGLONG last_prog = GetTickCount64();
    for (size_t ri = 0; ri < regions.size() && time_left(); ++ri) {
        Region& rg = regions[ri];
        const size_t rsz = rg.size > (1u << 30) ? (1u << 30) : rg.size;
        for (size_t off = 0; off + 8 <= rsz && time_left(); off += kChunk) {
            size_t n = (std::min)(kChunk, rsz - off) & ~static_cast<size_t>(7);
            if (n < 8) break;
            if (!read_mem(reinterpret_cast<const void*>(rg.base + off), buf.data(), n)) continue;
            bytes_read += n;
            for (size_t i = 0; i + 8 <= n; i += 8) {
                uintptr_t v = 0;
                std::memcpy(&v, buf.data() + i, 8);
                if (v < 0x10000ULL || v > 0x7FFFFFFFFFFFULL) continue;
                if (v & 7ULL) continue;
                ++words2;
                if (!in_ranges(v) || !mark_seen(v)) continue;
                ++candidates_seen;
                unsigned char tag[16];
                if (!read_mem(reinterpret_cast<const void*>(v), tag, sizeof(tag))) continue;
                if (tag[0] != kThreadTag && tag[8] != kThreadTag) continue;
                LuaProbe p = probe_lua_state(v, mb, msz);
                if (p.strong) {
                    cands.push_back({ v, p });
                    rg.candidates++;
                    if (cands.size() >= 16) goto pass2_done;
                } else if ((p.score & 4) && ((p.score & 8) || (p.score & 16))) {
                    if (near_misses.size() < 300) near_misses.push_back({ v, p });
                }
            }
            if (GetTickCount64() - last_prog >= 3000) {
                last_prog = GetTickCount64();
                char line[192];
                std::snprintf(line, sizeof(line),
                    "phase: pass 2 lua_State, read %.1f MB, %llu words, %llu candidates, %llu strong\n",
                    static_cast<double>(bytes_read) / (1024.0 * 1024.0),
                    static_cast<unsigned long long>(words2),
                    static_cast<unsigned long long>(candidates_seen),
                    static_cast<unsigned long long>(cands.size()));
                progress(line);
            }
        }
    }
pass2_done:
    if (!time_left()) timed_out = true;

    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.p.conf > b.p.conf; });
    std::sort(near_misses.begin(), near_misses.end(), [](const Cand& a, const Cand& b) { return bits(a.p.score) > bits(b.p.score); });

    if (!cands.empty()) {
        r.lua_state_candidate = reinterpret_cast<void*>(cands[0].addr);
        r.lua_state_confidence = cands[0].p.conf;
    }

    // Pass 3: group instance-name references by 32-byte base.
    progress("phase: pass 3 instance names\n");
    struct Inst { uintptr_t base; std::string name; size_t name_offset; int hits, names_near; };
    std::vector<Inst> insts;
    size_t named_refs = 0;
    for (const NameRef& nr : name_refs) {
        if (!is_known_name(nr.name)) continue;
        ++named_refs;
        uintptr_t base = nr.loc & ~static_cast<uintptr_t>(31);
        bool found = false;
        for (Inst& ic : insts) {
            if (ic.base == base) {
                ic.hits++;
                if (ic.name.empty()) { ic.name = nr.name; ic.name_offset = nr.loc - base; }
                found = true;
                break;
            }
        }
        if (!found) insts.push_back({ base, nr.name, nr.loc - base, 1, 0 });
    }
    for (Inst& ic : insts) {
        std::vector<std::string> names;
        for (const NameRef& nr : name_refs) {
            if (!is_known_name(nr.name)) continue;
            uintptr_t d = nr.loc > ic.base ? nr.loc - ic.base : ic.base - nr.loc;
            if (d >= 0x200) continue;
            bool dup = false;
            for (const std::string& s : names) if (s == nr.name) { dup = true; break; }
            if (!dup) names.push_back(nr.name);
        }
        ic.names_near = static_cast<int>(names.size());
    }
    std::sort(insts.begin(), insts.end(), [](const Inst& a, const Inst& b) {
        if (a.names_near != b.names_near) return a.names_near > b.names_near;
        return a.hits > b.hits;
    });

    auto find_inst = [&](const char* want) -> uintptr_t {
        for (const Inst& ic : insts) if (ic.name == want) return ic.base;
        return 0;
    };
    uintptr_t game_p = find_inst("DataModel"), players_p = find_inst("Players");
    uintptr_t lp_p = find_inst("LocalPlayer"), chr_p = find_inst("Character");
    uintptr_t hum_p = find_inst("Humanoid");
    if (game_p) { r.game_ptr = reinterpret_cast<void*>(game_p); r.game_confidence = 40; }
    if (players_p) { r.players_ptr = reinterpret_cast<void*>(players_p); r.players_confidence = 40; }
    if (lp_p) { r.local_player_ptr = reinterpret_cast<void*>(lp_p); r.local_player_confidence = 40; }
    if (chr_p) { r.character_ptr = reinterpret_cast<void*>(chr_p); r.character_confidence = 40; }
    if (hum_p) { r.humanoid_ptr = reinterpret_cast<void*>(hum_p); r.humanoid_confidence = 40; }

    if (hum_p) {
        for (size_t off = 0; off + 8 <= 512; off += 8) {
            uint64_t raw = 0;
            if (!read_mem(reinterpret_cast<const void*>(hum_p + off), &raw, 8)) continue;
            double d = 0.0;
            std::memcpy(&d, &raw, 8);
            if (d == 16.0) {
                r.walkspeed = 16.0; r.walkspeed_ok = true; r.walkspeed_confidence = 30;
                break;
            }
        }
    }

    if (cands.empty() && cluster_refs == 0) r.reason = "no lua_State candidate and no instance-name string refs";
    else if (cands.empty()) r.reason = "instance-name string refs found but no strong lua_State candidate";
    else if (cluster_refs == 0) r.reason = "lua_State candidate found but no instance-name string refs";
    else r.reason = "scan complete: " + std::to_string(cands.size()) + " lua_State candidate(s), " +
                    std::to_string(cluster_refs) + " instance-name ref(s)";
    if (timed_out) r.reason += " (time budget hit)";

    // Evidence.
    std::string& e = r.evidence;
    auto add = [&](const std::string& line) {
        if (e.size() + line.size() < kMaxEvidence) e += line;
    };
    char b[512];
    const ULONGLONG elapsed = GetTickCount64() - start_tick;
    std::snprintf(b, sizeof(b),
        "module_base=%s module_size=0x%llx regions_scanned=%llu bytes_scanned=%llu ptrs_checked=%llu timed_out=%d elapsed_ms=%llu\n",
        hex_ptr(r.module_base).c_str(), static_cast<unsigned long long>(r.module_size),
        static_cast<unsigned long long>(regions.size()), static_cast<unsigned long long>(bytes_read),
        static_cast<unsigned long long>(words_checked + words2), timed_out ? 1 : 0,
        static_cast<unsigned long long>(elapsed));
    add(b);
    std::snprintf(b, sizeof(b),
        "scan_plan=private_rw_then_image_rw regions_total=%llu committed=%llu private_rw=%llu image_rw=%llu mapped_skipped=%llu readonly_skipped=%llu guard_skipped=%llu reserved_skipped=%llu other_skipped=%llu\n",
        (unsigned long long)c.total, (unsigned long long)c.committed, (unsigned long long)c.private_rw,
        (unsigned long long)c.image_rw, (unsigned long long)c.mapped, (unsigned long long)c.readonly,
        (unsigned long long)c.guard, (unsigned long long)c.reserved, (unsigned long long)c.other);
    add(b);

    std::vector<Region> ranked = regions;
    std::sort(ranked.begin(), ranked.end(), [](const Region& a, const Region& b) {
        size_t sa = a.candidates * 1000 + a.name_refs, sb = b.candidates * 1000 + b.name_refs;
        if (sa != sb) return sa > sb;
        return a.size > b.size;
    });
    add("regions_detail:\n");
    for (size_t i = 0; i < ranked.size() && i < 30; ++i) {
        std::snprintf(b, sizeof(b), "  region base=%s size=0x%llx bucket=%d candidates=%llu name_refs=%llu\n",
                      hex_ptr(reinterpret_cast<void*>(ranked[i].base)).c_str(),
                      static_cast<unsigned long long>(ranked[i].size), ranked[i].bucket,
                      (unsigned long long)ranked[i].candidates, (unsigned long long)ranked[i].name_refs);
        add(b);
    }

    add("anchor_hits=" + std::to_string(anchors.size()) + "\n");
    for (size_t i = 0; i < anchors.size(); ++i) {
        std::snprintf(b, sizeof(b), "  anchor_%llu loc=%s target=%s near=%s\n",
                      (unsigned long long)(i + 1), hex_ptr(reinterpret_cast<void*>(anchors[i].loc)).c_str(),
                      hex_ptr(reinterpret_cast<void*>(anchors[i].target)).c_str(), anchors[i].near_sym);
        add(b);
    }
    add("code_anchor_count=" + std::to_string(anchors.size()) + "\n");
    add("words_checked=" + std::to_string(words_checked) + "\n");
    add("candidate_pointers=" + std::to_string(candidates_seen) + "\n");
    add("lua_state_candidates=" + std::to_string(cands.size()) + "\n");
    for (size_t i = 0; i < cands.size() && i < 10; ++i) {
        const LuaProbe& p = cands[i].p;
        std::snprintf(b, sizeof(b),
            "lua_state_candidate_%llu=%s confidence=%d layout=%d tt=0x%x status=0x%x selfref=%d selfref_off=0x%llx frealloc_in_module=%d stack=%s top=%s ci=%s g=%s\n",
            (unsigned long long)(i + 1), hex_ptr(reinterpret_cast<void*>(cands[i].addr)).c_str(),
            p.conf, p.layout, p.tt, p.status, p.selfref ? 1 : 0,
            (unsigned long long)p.selfref_off, p.frealloc_in_module ? 1 : 0,
            hex_ptr(reinterpret_cast<void*>(p.stack)).c_str(),
            hex_ptr(reinterpret_cast<void*>(p.top)).c_str(),
            hex_ptr(reinterpret_cast<void*>(p.ci)).c_str(),
            hex_ptr(reinterpret_cast<void*>(p.g)).c_str());
        add(b);
        add("  bytes=" + hex_dump(cands[i].addr, 64) + "\n");
    }
    if (cands.empty()) add("lua_state_candidate=0x0 confidence=0\n");

    add("near_miss_count=" + std::to_string(near_misses.size()) + "\n");
    for (size_t i = 0; i < near_misses.size() && i < 10; ++i) {
        std::snprintf(b, sizeof(b), "  near_miss_%llu=%s score=%d layout=%d why=%s\n",
                      (unsigned long long)(i + 1), hex_ptr(reinterpret_cast<void*>(near_misses[i].addr)).c_str(),
                      near_misses[i].p.score, near_misses[i].p.layout, probe_reason(near_misses[i].p).c_str());
        add(b);
    }

    add("string_cluster_refs=" + std::to_string(cluster_refs) + "\n");
    add("guard_string_refs=" + std::to_string(guard_refs) + "\n");
    add("instance_name_hits=" + std::to_string(named_refs) + "\n");
    add("instance_candidates=" + std::to_string(insts.size()) + "\n");
    for (size_t i = 0; i < name_refs.size() && i < 25; ++i) {
        std::snprintf(b, sizeof(b), "  string_ref loc=%s target=%s text=%s\n",
                      hex_ptr(reinterpret_cast<void*>(name_refs[i].loc)).c_str(),
                      hex_ptr(reinterpret_cast<void*>(name_refs[i].target)).c_str(),
                      name_refs[i].name.empty() ? "(unreadable)" : name_refs[i].name.c_str());
        add(b);
    }
    for (size_t i = 0; i < insts.size() && i < 20; ++i) {
        std::snprintf(b, sizeof(b), "inst_candidate_%llu base=%s name=%s name_offset=%llu hits=%d names_near=%d\n",
                      (unsigned long long)(i + 1), hex_ptr(reinterpret_cast<void*>(insts[i].base)).c_str(),
                      insts[i].name.empty() ? "(none)" : insts[i].name.c_str(),
                      (unsigned long long)insts[i].name_offset, insts[i].hits, insts[i].names_near);
        add(b);
        add("  bytes=" + hex_dump(insts[i].base, 64) + "\n");
    }

    add("game_ptr=" + hex_ptr(r.game_ptr) + " confidence=" + std::to_string(r.game_confidence) + "\n");
    add("players_ptr=" + hex_ptr(r.players_ptr) + " confidence=" + std::to_string(r.players_confidence) + "\n");
    add("local_player_ptr=" + hex_ptr(r.local_player_ptr) + " confidence=" + std::to_string(r.local_player_confidence) + "\n");
    add("character_ptr=" + hex_ptr(r.character_ptr) + " confidence=" + std::to_string(r.character_confidence) + "\n");
    add("humanoid_ptr=" + hex_ptr(r.humanoid_ptr) + " confidence=" + std::to_string(r.humanoid_confidence) + "\n");

    add("static_rva_checks:\n");
    auto check_rva = [&](const char* label, uintptr_t rva, size_t nbytes) {
        void* addr = reinterpret_cast<unsigned char*>(mod) + rva;
        bool rd = vxprobe::readable(addr, nbytes);
        std::snprintf(b, sizeof(b), "  %s RVA 0x%llx -> %s readable=%d\n", label,
                      (unsigned long long)rva, hex_ptr(addr).c_str(), rd ? 1 : 0);
        add(b);
    };
    check_rva("lua_newstate", kLuaNewstateRva, 16);
    check_rva("lua_resume", kLuaResumeRva, 16);
    check_rva("instance_string_cluster", kClusterRva, 16);
    check_rva("instance_access_guard_str", kGuardStrRva, 32);

    add("luau_layout_assumed: tt+0x00 status+0x03 top+0x08 base+0x10 global+0x18 ci+0x20 stack_last+0x28 stack+0x30 end_ci+0x38 base_ci+0x40 stacksize+0x48 nCcalls+0x50 gt+0x58\n");
    add("luau_layout2_fallback: next+0x00 tt+0x08 status+0x0b ... all fields +8\n");

    progress("done\n");
    return r;
}

std::string format_diag(const ScanResult& r, unsigned long pid) {
    std::string s;
    char buf[256];
    s += "vortex_executor_diag=1\n";
    s += "pid=" + std::to_string(pid) + "\n";
    s += "module_base=" + hex_ptr(r.module_base) + "\n";
    std::snprintf(buf, sizeof(buf), "module_size=0x%llx", static_cast<unsigned long long>(r.module_size));
    s += buf; s += "\n";
    s += "lua_state_candidate=" + hex_ptr(r.lua_state_candidate) + " confidence=" + std::to_string(r.lua_state_confidence) + "\n";
    s += "game_ptr=" + hex_ptr(r.game_ptr) + " confidence=" + std::to_string(r.game_confidence) + "\n";
    s += "players_ptr=" + hex_ptr(r.players_ptr) + " confidence=" + std::to_string(r.players_confidence) + "\n";
    s += "local_player_ptr=" + hex_ptr(r.local_player_ptr) + " confidence=" + std::to_string(r.local_player_confidence) + "\n";
    s += "character_ptr=" + hex_ptr(r.character_ptr) + " confidence=" + std::to_string(r.character_confidence) + "\n";
    s += "humanoid_ptr=" + hex_ptr(r.humanoid_ptr) + " confidence=" + std::to_string(r.humanoid_confidence) + "\n";
    std::snprintf(buf, sizeof(buf), "walkspeed=%.6g", r.walkspeed);
    s += "walkspeed="; s += buf;
    s += " ok=" + std::string(r.walkspeed_ok ? "1" : "0") + " confidence=" + std::to_string(r.walkspeed_confidence) + "\n";
    s += "reason=" + r.reason + "\n";
    s += "evidence:\n" + r.evidence + "\n";
    return s;
}

void write_diag(const std::wstring& dir, const ScanResult& r, unsigned long pid) {
    vxipc::ensure_dir(vxipc::temp_root());
    vxipc::ensure_dir(dir);
    vxipc::delete_file(vxipc::path_in_dir(dir, L"diag.txt"));
    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"diag.txt"), format_diag(r, pid));
}

bool consume_diag_trigger(const std::wstring& dir) {
    std::wstring p = vxipc::path_in_dir(dir, L"diag.trigger");
    if (!vxipc::file_exists(p)) return false;
    vxipc::delete_file(p);
    return true;
}

}  // namespace vxb
