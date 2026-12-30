// Real-game bridge for VxDll.dll.  Every read uses ReadProcessMemory on our own
// process; the kernel validates the range, so a bad pointer or a freed region
// can never crash Vortex and no __try is needed in the hot path.

#define _WIN32_WINNT 0x0A00
#define NOMINMAX
#include <windows.h>
#include <intrin.h>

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
const uintptr_t kClusterRva     = 0x59c3f18;  // instance-name string pool (RVA, layout research)
const size_t    kClusterSize    = 0x7b6;      // 0x59c46ce - 0x59c3f18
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
const size_t kBudgetMs = 45000;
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

// ---------------------------------------------------------------------------
// Lua state dump: walks the live registry, globals and string table.
// Luau fork in Vortex 0.12.0 (release 751 base):
//   lua_State: tt+0x00 status+0x03 top+0x08 base+0x10 global+0x18 ci+0x20
//              stack_last+0x28 stack+0x30 end_ci+0x38 base_ci+0x40
//              stacksize+0x48 nCcalls+0x50 gt+0x58
//   global_State (0x201c0): stringtable strt {hash+0, nuse+8, size+0xc} at +0,
//              frealloc +0x18, mainthread +0x308, registry TValue +0x620
//              (mainthread+0x308 is the self reference seen at 0x308)
//   UpVal: v+0x00 ttype+0x10
//   LuaTable: tt+0 marked+1 memcat+2 sizearray+8 array+0x10 node+0x20
//   TValue: value+0, tt int at +0xc (NIL 0, BOOL 1, NUM 3, VEC 4, STR 5, TAB 6,
//           FUNC 7, UDATA 8, THREAD 9, BUFFER 10, CLASS 11, OBJECT 12)
//   TString: tt+0, marked+1, memcat+2, atom+4, next+8, hash+0x10, len+0x14,
//            data+0x18
// ---------------------------------------------------------------------------

bool read_u64(uintptr_t addr, uint64_t* out) {
    return read_mem(reinterpret_cast<const void*>(addr), out, sizeof(*out));
}

bool read_u32(uintptr_t addr, uint32_t* out) {
    return read_mem(reinterpret_cast<const void*>(addr), out, sizeof(*out));
}

bool read_bytes(uintptr_t addr, void* out, size_t n) {
    return read_mem(reinterpret_cast<const void*>(addr), out, n);
}

// Reads a Lua TString.  Paired with the TValue type tag, the header is trusted:
// tt==5, len < 0x10000, data printable ASCII.  Returns false on any doubt.
bool read_tstring(uintptr_t ts, std::string* out, size_t max_len = 256) {
    out->clear();
    if (!ts) return false;
    unsigned char hdr[0x18];
    if (!read_bytes(ts, hdr, sizeof(hdr))) return false;
    if (hdr[0] != 5) return false;  // LUA_TSTRING
    if (hdr[1] > 16) return false;  // marked
    uint32_t len = 0;
    std::memcpy(&len, hdr + 0x14, 4);
    if (len == 0 || len > max_len) return false;
    std::string s(len, '\0');
    if (!read_bytes(ts + 0x18, &s[0], len)) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x20 || c > 0x7e) return false;
    }
    *out = s;
    return true;
}

bool looks_like_table(uintptr_t t) {
    if (!t || (t & 7)) return false;
    unsigned char hdr[0x28];
    if (!read_bytes(t, hdr, sizeof(hdr))) return false;
    if (hdr[0] != 6) return false;  // LUA_TTABLE
    if (hdr[1] > 16) return false;  // marked
    if (hdr[2] > 16) return false;  // memcat
    uint8_t lsizenode = hdr[6];
    int32_t sizearray = 0;
    std::memcpy(&sizearray, hdr + 8, 4);
    if (lsizenode > 28 || sizearray < 0 || sizearray > (1 << 24)) return false;
    uintptr_t array = 0, node = 0, mt = 0;
    std::memcpy(&mt, hdr + 0x10, 8);
    std::memcpy(&array, hdr + 0x18, 8);
    std::memcpy(&node, hdr + 0x20, 8);
    (void)mt;
    if (sizearray > 0 && !array) return false;
    if (lsizenode > 0 && !node) return false;
    return true;
}

struct TVal {
    int tt = -1;          // -1 unreadable
    uintptr_t gc = 0;     // value.gc for GC types
    double num = 0.0;
    bool b = false;
    uintptr_t vecptr = 0;
};

bool read_tval(uintptr_t addr, TVal* v) {
    if (!addr) return false;
    unsigned char raw[16];
    if (!read_bytes(addr, raw, sizeof(raw))) return false;
    int32_t tt = -1;
    std::memcpy(&tt, raw + 0xc, 4);
    if (tt < 0 || tt > 12) return false;
    v->tt = tt;
    std::memcpy(&v->gc, raw, 8);
    std::memcpy(&v->num, raw, 8);
    v->b = (raw[0] != 0);
    v->vecptr = 0;
    return true;
}

const char* tval_type_name(int tt) {
    switch (tt) {
        case 0: return "nil";
        case 1: return "bool";
        case 2: return "light";
        case 3: return "number";
        case 4: return "vector";
        case 5: return "string";
        case 6: return "table";
        case 7: return "function";
        case 8: return "userdata";
        case 9: return "thread";
        case 10: return "buffer";
        case 11: return "class";
        case 12: return "object";
        default: return "unknown";
    }
}

std::string sanitize(const std::string& s, size_t max_len = 40) {
    std::string o;
    for (size_t i = 0; i < s.size() && i < max_len; ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        o += (c >= 0x20 && c <= 0x7e) ? static_cast<char>(c) : '?';
    }
    return o;
}

// Value description used in dump lines: type plus a short readable preview.
struct ValInfo {
    int tt = -1;
    std::string text;  // string content, or number, or address
    uintptr_t gc = 0;
};

ValInfo describe_tval(const TVal& v) {
    ValInfo o;
    o.tt = v.tt;
    o.gc = v.gc;
    char b[64];
    switch (v.tt) {
        case 0: o.text = "nil"; break;
        case 1: o.text = v.b ? "true" : "false"; break;
        case 2: o.text = hex_ptr(reinterpret_cast<void*>(v.gc)); break;
        case 3: {
            std::snprintf(b, sizeof(b), "%.6g", v.num);
            o.text = b;
            break;
        }
        case 4: o.text = "vector"; break;
        case 5: {
            std::string s;
            if (read_tstring(v.gc, &s)) o.text = "\"" + sanitize(s) + "\"";
            else o.text = "(bad string)";
            break;
        }
        case 6: o.text = hex_ptr(reinterpret_cast<void*>(v.gc)); break;
        case 7: o.text = hex_ptr(reinterpret_cast<void*>(v.gc)); break;
        case 8: o.text = hex_ptr(reinterpret_cast<void*>(v.gc)); break;
        case 9: o.text = hex_ptr(reinterpret_cast<void*>(v.gc)); break;
        default: o.text = hex_ptr(reinterpret_cast<void*>(v.gc)); break;
    }
    return o;
}

struct DumpCtx {
    uintptr_t mb = 0;
    size_t msz = 0;
    std::string* e = nullptr;
    size_t max_evidence = 0;
    size_t tables_seen = 0, tables_with_mt = 0, strings_seen = 0;
    size_t runtime_name_hits = 0;
    std::vector<uintptr_t> seen_tables;  // bounded
    const char* const* names = nullptr;
    int name_count = 0;
};

// Returns true when the string is one of the runtime names we look for.
const char* match_runtime_name(const std::string& s) {
    static const char* const kNames[] = {
        "DataModel", "Players", "Workspace", "Humanoid", "Character", "WalkSpeed",
        "LocalPlayer", "Part", "Model", "Folder", "Camera", "BasePart", "Player",
        "Backpack", "Tool", "Sound", "Lighting", "Teams", "ReplicatedStorage",
        "StarterGui", "StarterPack", "StarterPlayer", "Debris", "RunService",
        "UserInputService", "TweenService", "HttpService", "GuiService", "ScreenGui",
        "Name", "ClassName", "Parent", "Children", "Attributes", "HumanoidRootPart",
        "Workspace", "Head", "Torso", "LeftLeg", "RightLeg", "LeftArm", "RightArm",
        "Health", "MaxHealth", "JumpPower", "HipHeight", "WalkSpeed", "PlayerGui",
        "Camera", "CurrentCamera", "PrimaryPart", "GetService", "GetChildren",
        "FindFirstChild", "WaitForChild", "IsA", nullptr
    };
    for (int i = 0; kNames[i]; ++i) if (s == kNames[i]) return kNames[i];
    return nullptr;
}

void dump_add(DumpCtx& c, const std::string& line) {
    if (!c.e) return;
    if (c.e->size() + line.size() > c.max_evidence) return;
    *c.e += line;
}

void dump_table(DumpCtx& c, uintptr_t t, int depth, const std::string& label) {
    if (!t || !looks_like_table(t)) return;
    for (uintptr_t seen : c.seen_tables) if (seen == t) return;
    if (c.seen_tables.size() >= 256) return;
    c.seen_tables.push_back(t);
    ++c.tables_seen;

    unsigned char hdr[0x28];
    if (!read_bytes(t, hdr, sizeof(hdr))) return;
    uint8_t lsizenode = hdr[6];
    int32_t sizearray = 0;
    std::memcpy(&sizearray, hdr + 8, 4);
    uintptr_t mt = 0, array = 0, node = 0;
    std::memcpy(&mt, hdr + 0x10, 8);
    std::memcpy(&array, hdr + 0x18, 8);
    std::memcpy(&node, hdr + 0x20, 8);

    char b[160];
    if (mt) {
        ++c.tables_with_mt;
        std::string mtname;
        if (looks_like_table(mt)) {
            // Look for a "__type" or "__name" key inside the metatable.
            unsigned char mhdr[0x28];
            if (read_bytes(mt, mhdr, sizeof(mhdr))) {
                uint8_t mls = mhdr[6];
                uintptr_t mnode = 0;
                std::memcpy(&mnode, mhdr + 0x20, 8);
                size_t mnodes = (size_t)1 << mls;
                for (size_t i = 0; i < mnodes && i < 64 && !mtname.size(); ++i) {
                    TVal k, v;
                    if (!read_tval(mnode + i * 32, &k) || k.tt != 5) continue;
                    std::string ks;
                    if (!read_tstring(k.gc, &ks)) continue;
                    if ((ks == "__type" || ks == "__name" || ks == "Name") && read_tval(mnode + i * 32 + 16, &v) && v.tt == 5) {
                        read_tstring(v.gc, &mtname);
                    }
                }
            }
        }
        std::snprintf(b, sizeof(b), "%s mt=%s%s%s\n", label.c_str(), hex_ptr(reinterpret_cast<void*>(mt)).c_str(),
                      mtname.empty() ? "" : " mtname=", mtname.c_str());
        dump_add(c, b);
    } else {
        std::snprintf(b, sizeof(b), "%s (no mt) array=%d lsizenode=%u\n", label.c_str(), sizearray, lsizenode);
        dump_add(c, b);
    }

    // Limit the walk by depth and by evidence size.
    if (depth > 2) return;
    if (c.e && c.e->size() > c.max_evidence - 1024) return;

    size_t printed = 0;
    if (array && sizearray > 0) {
        int lim = sizearray < 8 ? sizearray : 8;
        for (int i = 0; i < lim; ++i) {
            TVal v;
            if (!read_tval(array + (size_t)i * 16, &v)) continue;
            ValInfo vi = describe_tval(v);
            std::snprintf(b, sizeof(b), "%s  [%d] %s %s\n", label.c_str(), i + 1, tval_type_name(vi.tt), vi.text.c_str());
            dump_add(c, b);
            if (vi.tt == 6 && vi.gc && depth < 2) dump_table(c, vi.gc, depth + 1, label + "  ");
        }
        ++printed;
    }
    if (node && lsizenode > 0) {
        size_t nodes = (size_t)1 << lsizenode;
        size_t lim = nodes < 16 ? nodes : 16;
        for (size_t i = 0; i < lim; ++i) {
            unsigned char raw[32];
            if (!read_bytes(node + i * 32, raw, sizeof(raw))) continue;
            TVal v, k;
            if (!read_tval(node + i * 32, &v)) continue;
            if (!read_tval(node + i * 32 + 16, &k)) continue;
            if (k.tt == -1) continue;
            ValInfo vi = describe_tval(v);
            ValInfo ki = describe_tval(k);
            // Only print non-nil keys, or values that look interesting.
            std::snprintf(b, sizeof(b), "%s  [%s] %s %s\n", label.c_str(), ki.text.c_str(),
                          tval_type_name(vi.tt), vi.text.c_str());
            dump_add(c, b);
            if (vi.tt == 6 && vi.gc && depth < 2) dump_table(c, vi.gc, depth + 1, label + "  ");
        }
        ++printed;
    }
    (void)printed;
}

std::string dump_lua() {
    std::string e;
    const size_t kMax = 44000;
    HMODULE mod = GetModuleHandleW(nullptr);
    const uintptr_t mb = reinterpret_cast<uintptr_t>(mod);
    const size_t msz = module_size(mod);
    DumpCtx c;
    c.mb = mb;
    c.msz = msz;
    c.e = &e;
    c.max_evidence = kMax;

    char b[256];
    std::snprintf(b, sizeof(b), "lua_dump=v1 module_base=0x%llx\n", (unsigned long long)mb);
    dump_add(c, b);

    ScanResult sr = scan();
    uintptr_t L = reinterpret_cast<uintptr_t>(sr.lua_state_candidate);
    std::snprintf(b, sizeof(b), "lua_state=%s confidence=%d\n", hex_ptr(sr.lua_state_candidate).c_str(), sr.lua_state_confidence);
    dump_add(c, b);
    if (!L) {
        e += "lua_state_missing\n";
        return e;
    }

    unsigned char hdr[kHdrBytes];
    if (!read_bytes(L, hdr, sizeof(hdr))) {
        e += "lua_state_unreadable\n";
        return e;
    }
    uint64_t g = 0, top = 0, base_ptr = 0, gt = 0, ci = 0;
    std::memcpy(&top, hdr + 0x08, 8);
    std::memcpy(&base_ptr, hdr + 0x10, 8);
    std::memcpy(&g, hdr + 0x18, 8);
    std::memcpy(&ci, hdr + 0x20, 8);
    std::memcpy(&gt, hdr + 0x58, 8);
    std::snprintf(b, sizeof(b), "lua_state_fields tt=0x%x status=0x%x top=0x%llx base=0x%llx global=0x%llx ci=0x%llx gt=0x%llx\n",
                  hdr[0], hdr[3], (unsigned long long)top, (unsigned long long)base_ptr,
                  (unsigned long long)g, (unsigned long long)ci, (unsigned long long)gt);
    dump_add(c, b);

    // ---- global_State: registry, mainthread, string table ----
    if (g) {
        uint64_t strt_hash = 0, mainthread = 0;
        uint32_t nuse = 0;
        int32_t ssize = 0;
        read_u64(g + 0x00, &strt_hash);
        read_u32(g + 0x08, &nuse);
        read_u32(g + 0x0c, reinterpret_cast<uint32_t*>(&ssize));
        read_u64(g + 0x308, &mainthread);
        std::snprintf(b, sizeof(b), "global strt_hash=0x%llx nuse=%u size=%d mainthread@0x308=0x%llx (L=%d)\n",
                      (unsigned long long)strt_hash, nuse, ssize, (unsigned long long)mainthread,
                      mainthread == static_cast<uint64_t>(L) ? 1 : 0);
        dump_add(c, b);

        std::vector<std::pair<size_t, uintptr_t>> reg_cands;
        // Registry TValue at g+0x620 (verified, layout research).
        {
            TVal v;
            if (read_tval(g + 0x620, &v) && v.tt == 6 && v.gc && looks_like_table(v.gc)) {
                reg_cands.push_back({ 0x620, v.gc });
            }
        }
        // Also scan the first part of global_State in case Vortex moved it.
        for (size_t off = 0; off + 16 <= 0x2000; off += 8) {
            TVal v;
            if (!read_tval(g + off, &v)) continue;
            if (v.tt != 6) continue;
            if (!v.gc || !looks_like_table(v.gc)) continue;
            bool dup = false;
            for (auto& rc : reg_cands) if (rc.second == v.gc) { dup = true; break; }
            if (dup) continue;
            reg_cands.push_back({ off, v.gc });
        }
        std::snprintf(b, sizeof(b), "registry_table_candidates=%llu\n", (unsigned long long)reg_cands.size());
        dump_add(c, b);
        for (size_t i = 0; i < reg_cands.size() && i < 6; ++i) {
            std::snprintf(b, sizeof(b), "  reg_cand off=0x%llx table=0x%llx\n",
                          (unsigned long long)reg_cands[i].first, (unsigned long long)reg_cands[i].second);
            dump_add(c, b);
        }
        // Dump the largest candidate table (most entries) as the registry.
        uintptr_t reg = 0;
        size_t best_nodes = 0;
        for (auto& rc : reg_cands) {
            unsigned char th[0x28];
            if (!read_bytes(rc.second, th, sizeof(th))) continue;
            uint8_t ls = th[6];
            size_t nodes = (size_t)1 << ls;
            if (nodes > best_nodes) { best_nodes = nodes; reg = rc.second; }
        }
        if (reg && looks_like_table(reg)) {
            std::snprintf(b, sizeof(b), "registry_table=%s nodes=%llu\n", hex_ptr(reinterpret_cast<void*>(reg)).c_str(),
                          (unsigned long long)best_nodes);
            dump_add(c, b);
            dump_table(c, reg, 0, "  reg");
        }

        // Globals table.
        if (gt && looks_like_table(gt)) {
            std::snprintf(b, sizeof(b), "globals_table=%s\n", hex_ptr(reinterpret_cast<void*>(gt)).c_str());
            dump_add(c, b);
            dump_table(c, gt, 0, "  gt");
        } else {
            dump_add(c, "globals_table unreadable\n");
        }

        // String table: strt.hash is TString**, size buckets, TString* chains via next.
        if (strt_hash && ssize > 0 && ssize <= (1 << 22)) {
            std::snprintf(b, sizeof(b), "string_table buckets=%d nuse=%u\n", ssize, nuse);
            dump_add(c, b);
            size_t scanned = 0, listed = 0, hits = 0;
            for (int bi = 0; bi < ssize; ++bi) {
                uintptr_t head = 0;
                if (!read_u64(strt_hash + (size_t)bi * 8, &head)) continue;
                uintptr_t ts = head;
                int guard = 0;
                while (ts && guard++ < 64) {
                    ++scanned;
                    std::string s;
                    if (!read_tstring(ts, &s)) break;
                    if (const char* nm = match_runtime_name(s)) {
                        ++hits;
                        if (listed < 120) {
                            std::snprintf(b, sizeof(b), "  str_hit=%s addr=0x%llx text=\"%s\"\n",
                                          nm, (unsigned long long)ts, sanitize(s).c_str());
                            dump_add(c, b);
                            ++listed;
                        }
                    }
                    uint64_t next = 0;
                    if (!read_u64(ts + 0x08, &next)) break;
                    ts = static_cast<uintptr_t>(next);
                }
            }
            std::snprintf(b, sizeof(b), "string_table_scanned=%llu runtime_name_hits=%llu listed=%llu\n",
                          (unsigned long long)scanned, (unsigned long long)hits, (unsigned long long)listed);
            dump_add(c, b);
            c.runtime_name_hits = hits;
        } else {
            dump_add(c, "string_table unavailable\n");
        }
    } else {
        dump_add(c, "global_state missing\n");
    }

    // ---- guard function disassembly around the xref RVA 0x2321634 ----
    {
        const uintptr_t xref_rva = 0x2321634;
        const uintptr_t func_rva = 0x2321420;
        const size_t func_size = 0x67c;
        uintptr_t xref = mb + xref_rva;
        unsigned char code[24];
        std::snprintf(b, sizeof(b), "guard_func rva=0x%llx size=0x%llx xref_rva=0x%llx xref_addr=0x%llx guard_str=0x%llx\n",
                      (unsigned long long)func_rva, (unsigned long long)func_size,
                      (unsigned long long)xref_rva, (unsigned long long)xref, (unsigned long long)(mb + kGuardStrRva));
        dump_add(c, b);
        if (read_bytes(xref, code, sizeof(code))) {
            std::string hex;
            for (size_t i = 0; i < sizeof(code); ++i) {
                std::snprintf(b, sizeof(b), "%02x ", code[i]);
                hex += b;
            }
            dump_add(c, "guard_xref_bytes=" + hex + "\n");
        }
        // Entry of the Display::fmt function around the xref.
        unsigned char entry[48];
        if (read_bytes(mb + func_rva, entry, sizeof(entry))) {
            std::string hex;
            for (size_t i = 0; i < sizeof(entry); ++i) {
                std::snprintf(b, sizeof(b), "%02x ", entry[i]);
                hex += b;
            }
            dump_add(c, "guard_func_entry_bytes=" + hex + "\n");
        }
    }

    std::snprintf(b, sizeof(b), "tables_seen=%llu tables_with_mt=%llu runtime_name_hits=%llu bytes=%llu\n",
                  (unsigned long long)c.tables_seen, (unsigned long long)c.tables_with_mt,
                  (unsigned long long)c.runtime_name_hits, (unsigned long long)e.size());
    dump_add(c, b);
    return e;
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

bool consume_dump_lua_trigger(const std::wstring& dir) {
    std::wstring p = vxipc::path_in_dir(dir, L"dump_lua.trigger");
    if (!vxipc::file_exists(p)) return false;
    vxipc::delete_file(p);
    return true;
}

bool consume_dump_hook_trigger(const std::wstring& dir) {
    std::wstring p = vxipc::path_in_dir(dir, L"dump_hook.trigger");
    if (!vxipc::file_exists(p)) return false;
    vxipc::delete_file(p);
    return true;
}

// ---------------------------------------------------------------------------
// Instance-access guard hook (RVA 0x2321420).
// ---------------------------------------------------------------------------
namespace {
const size_t kHookCap = 4096;
struct HookEntry {
    uint64_t instance = 0;
    uint32_t type_code = 0;
    uint64_t rdx = 0, r8 = 0, r9 = 0;
    uint64_t caller_rva = 0;
    uint8_t  bytes[16] = {};
};
HookEntry g_hook_buf[kHookCap] = {};
volatile LONG g_hook_idx = 0;
uint64_t g_hook_type_counts[256] = {};
volatile bool g_hook_enabled = false;
bool g_hook_installed = false;
uintptr_t g_hook_mod_base = 0;
uint8_t g_hook_orig[14] = {};
void* g_hook_tramp = nullptr;
uintptr_t g_hook_target = 0;

extern "C" void __fastcall hook_entry(void* instance, void* a2, void* a3, void* a4);
}

bool install_instance_hook(uintptr_t module_base) {
    if (g_hook_installed) return true;
    g_hook_mod_base = module_base;
    g_hook_target = module_base + 0x2321420;
    memcpy(g_hook_orig, reinterpret_cast<void*>(g_hook_target), 14);
    // Trampoline: reproduce the guard prologue with an absolute R8 base.
    g_hook_tramp = VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!g_hook_tramp) return false;
    uint8_t* p = static_cast<uint8_t*>(g_hook_tramp);
    p[0] = 0x48; p[1] = 0x83; p[2] = 0xec; p[3] = 0x58;
    p[4] = 0x48; p[5] = 0x8b; p[6] = 0x01;
    p[7] = 0x49; p[8] = 0xb8;
    *reinterpret_cast<uint64_t*>(p + 9) = g_hook_target + 0x3180220;
    p[17] = 0x49; p[18] = 0x63; p[19] = 0x04; p[20] = 0x80;
    p[21] = 0x4c; p[22] = 0x01; p[23] = 0xc0;
    p[24] = 0xff; p[25] = 0xe0;
    DWORD oldp;
    VirtualProtect(g_hook_tramp, 64, PAGE_EXECUTE_READ, &oldp);
    // Patch original 14 bytes with jmp to hook_entry.
    VirtualProtect(reinterpret_cast<void*>(g_hook_target), 14, PAGE_EXECUTE_READWRITE, &oldp);
    uint8_t* q = reinterpret_cast<uint8_t*>(g_hook_target);
    q[0] = 0x48; q[1] = 0xb8;
    *reinterpret_cast<uint64_t*>(q + 2) = reinterpret_cast<uint64_t>(hook_entry);
    q[10] = 0xff; q[11] = 0xe0;
    q[12] = 0x90; q[13] = 0x90;
    VirtualProtect(reinterpret_cast<void*>(g_hook_target), 14, PAGE_EXECUTE_READ, &oldp);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(g_hook_target), 14);
    g_hook_installed = true;
    return true;
}

bool uninstall_instance_hook() {
    if (!g_hook_installed) return true;
    DWORD oldp;
    VirtualProtect(reinterpret_cast<void*>(g_hook_target), 14, PAGE_EXECUTE_READWRITE, &oldp);
    memcpy(reinterpret_cast<void*>(g_hook_target), g_hook_orig, 14);
    VirtualProtect(reinterpret_cast<void*>(g_hook_target), 14, PAGE_EXECUTE_READ, &oldp);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(g_hook_target), 14);
    g_hook_installed = false;
    return true;
}

bool instance_hook_installed() { return g_hook_installed; }
void set_instance_hook_enabled(bool on) { g_hook_enabled = on; }
bool instance_hook_enabled() { return g_hook_enabled; }

extern "C" void __fastcall hook_entry(void* instance, void* a2, void* a3, void* a4) {
    if (g_hook_enabled) { __try {
        uint32_t tc = 0xFFFFFFFFu;
        __try { tc = *reinterpret_cast<uint32_t*>(instance); } __except (EXCEPTION_EXECUTE_HANDLER) { tc = 0xFFFFFFFFu; }
        uint8_t bytes[16] = {};
        __try { memcpy(bytes, instance, 16); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        LONG i = InterlockedIncrement(&g_hook_idx);
        size_t slot = (static_cast<size_t>(i) - 1) % kHookCap;
        g_hook_buf[slot].instance = reinterpret_cast<uint64_t>(instance);
        g_hook_buf[slot].type_code = tc;
        g_hook_buf[slot].rdx = reinterpret_cast<uint64_t>(a2);
        g_hook_buf[slot].r8 = reinterpret_cast<uint64_t>(a3);
        g_hook_buf[slot].r9 = reinterpret_cast<uint64_t>(a4);
        g_hook_buf[slot].caller_rva = reinterpret_cast<uint64_t>(_ReturnAddress()) - g_hook_mod_base;
        memcpy(g_hook_buf[slot].bytes, bytes, 16);
        if (tc < 256) InterlockedIncrement64(reinterpret_cast<LONG64*>(&g_hook_type_counts[tc]));
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    typedef void (__fastcall *TrampFn)(void*, void*, void*, void*);
    __try { ((TrampFn)g_hook_tramp)(instance, a2, a3, a4); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// ---------------------------------------------------------------------------
// Property getter hook (RVA 0x23ffd00, BasePart Size getter).
// Prologue (13 bytes): 56 57 53 48 83 ec 60 48 89 d6 48 89 cf
//   push rsi; push rdi; push rbx; sub rsp,0x60; mov rsi,rdx; mov rdi,rcx
// ---------------------------------------------------------------------------
namespace {
const size_t kPropCap = 4096;
struct PropEntry {
    uint64_t instance = 0;
    uint32_t type_code = 0;
    uint64_t rdx = 0, r8 = 0, caller_rva = 0;
};
PropEntry g_prop_buf[kPropCap] = {};
volatile LONG g_prop_idx = 0;
uint64_t g_prop_type_counts[256] = {};
volatile bool g_prop_enabled = false;
bool g_prop_installed = false;
uintptr_t g_prop_mod_base = 0;
uint8_t g_prop_orig[13] = {};
void* g_prop_tramp = nullptr;
uintptr_t g_prop_target = 0;

extern "C" void __fastcall prop_hook_entry(void* instance, void* a2, void* a3, void* a4);
}

bool install_property_hook(uintptr_t module_base) {
    if (g_prop_installed) return true;
    g_prop_mod_base = module_base;
    g_prop_target = module_base + 0x23ffd00;
    memcpy(g_prop_orig, reinterpret_cast<void*>(g_prop_target), 13);
    g_prop_tramp = VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!g_prop_tramp) return false;
    uint8_t* p = static_cast<uint8_t*>(g_prop_tramp);
    memcpy(p, g_prop_orig, 13);
    // Absolute jmp back to target + 13: 48 b8 imm64 ff e0
    p[13] = 0x48; p[14] = 0xb8;
    *reinterpret_cast<uint64_t*>(p + 15) = g_prop_target + 13;
    p[23] = 0xff; p[24] = 0xe0;
    DWORD oldp;
    VirtualProtect(g_prop_tramp, 64, PAGE_EXECUTE_READ, &oldp);
    VirtualProtect(reinterpret_cast<void*>(g_prop_target), 13, PAGE_EXECUTE_READWRITE, &oldp);
    uint8_t* q = reinterpret_cast<uint8_t*>(g_prop_target);
    q[0] = 0x48; q[1] = 0xb8;
    *reinterpret_cast<uint64_t*>(q + 2) = reinterpret_cast<uint64_t>(prop_hook_entry);
    q[10] = 0xff; q[11] = 0xe0;
    q[12] = 0x90;
    VirtualProtect(reinterpret_cast<void*>(g_prop_target), 13, PAGE_EXECUTE_READ, &oldp);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(g_prop_target), 13);
    g_prop_installed = true;
    return true;
}

bool uninstall_property_hook() {
    if (!g_prop_installed) return true;
    DWORD oldp;
    VirtualProtect(reinterpret_cast<void*>(g_prop_target), 13, PAGE_EXECUTE_READWRITE, &oldp);
    memcpy(reinterpret_cast<void*>(g_prop_target), g_prop_orig, 13);
    VirtualProtect(reinterpret_cast<void*>(g_prop_target), 13, PAGE_EXECUTE_READ, &oldp);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(g_prop_target), 13);
    g_prop_installed = false;
    return true;
}

bool property_hook_installed() { return g_prop_installed; }
void set_property_hook_enabled(bool on) { g_prop_enabled = on; }
bool property_hook_enabled() { return g_prop_enabled; }

extern "C" void __fastcall prop_hook_entry(void* instance, void* a2, void* a3, void* a4) {
    if (g_prop_enabled) { __try {
        uint32_t tc = 0xFFFFFFFFu;
        __try { tc = *reinterpret_cast<uint32_t*>(instance); } __except (EXCEPTION_EXECUTE_HANDLER) { tc = 0xFFFFFFFFu; }
        LONG i = InterlockedIncrement(&g_prop_idx);
        size_t slot = (static_cast<size_t>(i) - 1) % kPropCap;
        g_prop_buf[slot].instance = reinterpret_cast<uint64_t>(instance);
        g_prop_buf[slot].type_code = tc;
        g_prop_buf[slot].rdx = reinterpret_cast<uint64_t>(a2);
        g_prop_buf[slot].r8 = reinterpret_cast<uint64_t>(a3);
        g_prop_buf[slot].caller_rva = reinterpret_cast<uint64_t>(_ReturnAddress()) - g_prop_mod_base;
        if (tc < 256) InterlockedIncrement64(reinterpret_cast<LONG64*>(&g_prop_type_counts[tc]));
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    typedef void (__fastcall *TrampFn)(void*, void*, void*, void*);
    __try { ((TrampFn)g_prop_tramp)(instance, a2, a3, a4); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void publish_hook_meta(const std::wstring& dir) {
    char b[512];
    std::snprintf(b, sizeof(b),
                  "buf=0x%llx cap=%llu idx_addr=0x%llx counts=0x%llx installed=%d enabled=%d mod=0x%llx\n"
                  "prop_buf=0x%llx prop_cap=%llu prop_idx_addr=0x%llx prop_installed=%d prop_enabled=%d\n",
                  (unsigned long long)g_hook_buf, (unsigned long long)kHookCap,
                  (unsigned long long)&g_hook_idx, (unsigned long long)g_hook_type_counts,
                  g_hook_installed ? 1 : 0, g_hook_enabled ? 1 : 0, (unsigned long long)g_hook_mod_base,
                  (unsigned long long)g_prop_buf, (unsigned long long)kPropCap,
                  (unsigned long long)&g_prop_idx,
                  g_prop_installed ? 1 : 0, g_prop_enabled ? 1 : 0);
    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"hook_meta.txt"), std::string(b));
}

std::string dump_hook() {
    std::string e;
    char b[256];
    std::snprintf(b, sizeof(b), "hook_installed=%d enabled=%d total=%ld\n", g_hook_installed ? 1 : 0, g_hook_enabled ? 1 : 0, g_hook_idx);
    e += b;
    e += "type_counts:\n";
    for (int i = 0; i < 256; ++i) {
        if (g_hook_type_counts[i]) {
            std::snprintf(b, sizeof(b), "  type=%d count=%llu\n", i, (unsigned long long)g_hook_type_counts[i]);
            e += b;
        }
    }
    // Property getter hook summary and latest up to 10 entries.
    std::snprintf(b, sizeof(b), "prop_total=%ld\n", g_prop_idx);
    e += b;
    {
        LONG pt = g_prop_idx;
        LONG pstart = pt - 10;
        if (pstart < 0) pstart = 0;
        for (LONG i = pstart; i < pt; ++i) {
            size_t slot = (static_cast<size_t>(i)) % kPropCap;
            PropEntry& pe = g_prop_buf[slot];
            std::snprintf(b, sizeof(b), "type=%u inst=0x%llx rdx=0x%llx r8=0x%llx caller_rva=0x%llx\n",
                          pe.type_code, (unsigned long long)pe.instance,
                          (unsigned long long)pe.rdx, (unsigned long long)pe.r8, (unsigned long long)pe.caller_rva);
            e += b;
        }
    }
    // Latest 200 entries.
    LONG total = g_hook_idx;
    LONG start = total - 200;
    if (start < 0) start = 0;
    e += "entries (latest up to 200):\n";
    for (LONG i = start; i < total; ++i) {
        size_t slot = (static_cast<size_t>(i)) % kHookCap;
        HookEntry& he = g_hook_buf[slot];
        std::snprintf(b, sizeof(b), "  idx=%ld inst=0x%llx type=%u rdx=0x%llx r8=0x%llx r9=0x%llx caller_rva=0x%llx bytes=",
                      i, (unsigned long long)he.instance, he.type_code,
                      (unsigned long long)he.rdx, (unsigned long long)he.r8, (unsigned long long)he.r9,
                      (unsigned long long)he.caller_rva);
        e += b;
        for (int j = 0; j < 16; ++j) {
            std::snprintf(b, sizeof(b), "%02x", he.bytes[j]);
            e += b;
        }
        e += "\n";
    }
    // Xref scan.
    if (g_hook_mod_base && !IsBadReadPtr(reinterpret_cast<void*>(g_hook_mod_base), sizeof(IMAGE_DOS_HEADER))) {
        HMODULE mod = reinterpret_cast<HMODULE>(g_hook_mod_base);
        size_t msz = 0;
        // module size from PE headers
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(mod);
        if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
            auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(reinterpret_cast<uint8_t*>(mod) + dos->e_lfanew);
            msz = nt->OptionalHeader.SizeOfImage;
        }
        e += scan_jump_table_xrefs(g_hook_mod_base, msz);
    }
    return e;
}

std::string scan_jump_table_xrefs(uintptr_t module_base, size_t module_size) {
    std::string e;
    if (!module_base || !module_size) return e;
    uintptr_t jt = module_base + 0x54a1640;
    // collect matching RVAs
    std::vector<uintptr_t> hits;
    const uint8_t* base = reinterpret_cast<const uint8_t*>(module_base);
    for (size_t i = 0; i + 7 <= module_size; ++i) {
        if (base[i] == 0x4c && base[i+1] == 0x8d && base[i+2] == 0x05) {
            int32_t rel;
            memcpy(&rel, base + i + 3, 4);
            uintptr_t target = (module_base + i) + 7 + rel;
            if (target >= jt && target < jt + 0x400) {
                hits.push_back(module_base + i);
            }
        }
    }
    char b[128];
    std::snprintf(b, sizeof(b), "jump_table_xrefs=%llu\n", (unsigned long long)hits.size());
    e += b;
    for (size_t i = 0; i < hits.size() && i < 64; ++i) {
        std::snprintf(b, sizeof(b), "  xref_rva=0x%llx\n", (unsigned long long)(hits[i] - module_base));
        e += b;
    }
    return e;
}

int consume_hook_toggle(const std::wstring& dir) {
    std::wstring en = vxipc::path_in_dir(dir, L"hook.enable");
    std::wstring dis = vxipc::path_in_dir(dir, L"hook.disable");
    if (vxipc::file_exists(en)) { vxipc::delete_file(en); return 1; }
    if (vxipc::file_exists(dis)) { vxipc::delete_file(dis); return -1; }
    return 0;
}



// ---- live world instance probe -------------------------------------------
namespace {
bool wp_rpm(uintptr_t addr, void* buf, size_t n) {
    if (!addr || !buf || !n) return false;
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), buf, n, &got) && got == n;
}
std::string wp_hex(const uint8_t* p, size_t n) {
    std::string s; char h[4];
    for (size_t i = 0; i < n; ++i) { std::snprintf(h, sizeof(h), "%02x", p[i]); s += h; if (i + 1 < n) s += " "; }
    return s;
}
bool wp_printable(const uint8_t* p, size_t n) {
    if (!n) return false;
    for (size_t i = 0; i < n; ++i) if (p[i] < 0x20 || p[i] > 0x7e) return false;
    return true;
}
bool wp_read_str(uintptr_t ptr, uint64_t len, std::string* text, std::string* hexout) {
    if (!ptr || ptr < 0x10000 || len == 0 || len > 256) return false;
    std::vector<uint8_t> b(static_cast<size_t>(len));
    if (!wp_rpm(ptr, b.data(), b.size())) return false;
    if (!wp_printable(b.data(), b.size())) return false;
    text->assign(reinterpret_cast<const char*>(b.data()), b.size());
    *hexout = wp_hex(b.data(), b.size());
    return true;
}
bool wp_read_rust_string(uintptr_t base, std::string* text, std::string* hexout, uint64_t* pptr, uint64_t* plen) {
    uint64_t p = 0, l = 0;
    if (!wp_rpm(base, &p, 8) || !wp_rpm(base + 8, &l, 8)) return false;
    if (pptr) *pptr = p;
    if (plen) *plen = l;
    return wp_read_str(p, l, text, hexout);
}
bool wp_read_class_name(uintptr_t cls, std::string* text, std::string* hexout) {
    if (!cls) return false;
    uint64_t p = 0, l = 0;
    if (!wp_rpm(cls, &p, 8) || !wp_rpm(cls + 8, &l, 8)) return false;
    return wp_read_str(p, l, text, hexout);
}
struct WpHit { int kind; uintptr_t hit; const char* tname; };
struct WpInst {
    uintptr_t hit = 0;      // address where class record pointer is stored
    uintptr_t instance = 0; // resolved instance base
    int instance_off = 0x98; // offset within instance where class record pointer lives
    uintptr_t cls = 0;      // class record pointer stored at hit (read via deref)
    const char* tname = "";
    std::string clsname, clsname_hex;
    std::string name, name_hex;
    uint64_t nameptr = 0, namelen = 0;
};
}  // namespace

static std::vector<WpHit> wp_collect_hits(uint64_t* hit_counts, uint64_t* scanned_out, uint64_t* total_out) {
    uintptr_t mb = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    struct Target { const char* name; int kind; uintptr_t va; };
    Target targets[] = {
        {"BasePart", 1, mb + 0x7967c38}, {"Part", 1, mb + 0x795a308},
        {"MeshPart", 1, mb + 0x78b0030}, {"SpawnLocation", 1, mb + 0x7872f00},
        {"Seat", 1, mb + 0x79cefe8},
    };
    std::vector<WpHit> hits;
    uint64_t hitc[5] = {0,0,0,0,0};
    uint64_t scanned = 0, total_hits = 0;
    const uint64_t kCap = 2600000000ULL;
    uintptr_t addr = 0; MEMORY_BASIC_INFORMATION mbi;
    while (addr < 0x7ffffffff000ULL && VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi))) {
        uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress); size_t rsz = mbi.RegionSize;
        if (base + rsz < base) break;
        bool ok = mbi.State == MEM_COMMIT && (mbi.Type == MEM_PRIVATE || mbi.Type == MEM_MAPPED) &&
                  (mbi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)) &&
                  !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS));
        if (ok) {
            std::vector<uint8_t> buf(1 << 20); size_t off = 0;
            while (off < rsz && scanned < kCap) {
                size_t n = std::min<size_t>(1 << 20, rsz - off);
                if (n < 8) break;
                if (wp_rpm(base + off, buf.data(), n)) {
                    for (size_t i = 0; i + 8 <= n; i += 8) {
                        uint64_t v = 0; std::memcpy(&v, buf.data() + i, 8);
                        for (size_t ti = 0; ti < 5; ++ti) {
                            if (v == targets[ti].va) {
                                hitc[ti]++; total_hits++;
                                if (hits.size() < 5000) hits.push_back({1, base + off + i, targets[ti].name});
                            }
                        }
                    }
                    scanned += n;
                }
                off += n;
            }
        }
        addr = base + rsz;
    }
    if (hit_counts) for (int i = 0; i < 5; ++i) hit_counts[i] = hitc[i];
    if (scanned_out) *scanned_out = scanned;
    if (total_out) *total_out = total_hits;
    return hits;
}

static std::vector<WpInst> wp_build_instances(const std::vector<WpHit>& hits) {
    std::vector<WpInst> out;
    for (const auto& h : hits) {
        WpInst c;
        c.hit = h.hit;
        c.tname = h.tname;
        uint64_t cls = 0;
        if (wp_rpm(h.hit, &cls, 8)) c.cls = cls;
        int chosen = 0x98;
        uintptr_t inst = 0;
        {
            std::string t, hx; uint64_t p = 0, l = 0;
            uintptr_t cand = (h.hit >= 0x98) ? (h.hit - 0x98) : 0;
            if (cand && wp_read_rust_string(cand, &t, &hx, &p, &l)) { inst = cand; chosen = 0x98; }
            else {
                for (int off = 0x80; off <= 0xb0; off += 8) {
                    if (off == 0x98) continue;
                    uintptr_t c2 = (h.hit >= (size_t)off) ? (h.hit - off) : 0;
                    std::string t2, hx2; uint64_t p2 = 0, l2 = 0;
                    if (c2 && wp_read_rust_string(c2, &t2, &hx2, &p2, &l2)) { inst = c2; chosen = off; break; }
                }
            }
            if (!inst) { inst = (h.hit >= 0x98) ? (h.hit - 0x98) : 0; chosen = 0x98; }
        }
        c.instance = inst;
        c.instance_off = chosen;
        std::string cn, cnh;
        wp_read_class_name(c.cls, &cn, &cnh);
        c.clsname = cn; c.clsname_hex = cnh;
        std::string name, nameh; uint64_t np = 0, nl = 0;
        if (c.instance && wp_read_rust_string(c.instance, &name, &nameh, &np, &nl)) {
            c.name = name; c.name_hex = nameh; c.nameptr = np; c.namelen = nl;
        }
        out.push_back(c);
    }
    std::sort(out.begin(), out.end(), [](const WpInst& a, const WpInst& b) { return a.hit < b.hit; });
    return out;
}

std::string world_probe(const std::wstring& dir) {
    uint64_t hit_counts[5] = {0,0,0,0,0};
    uint64_t scanned = 0, total_hits = 0;
    std::vector<WpHit> hits = wp_collect_hits(hit_counts, &scanned, &total_hits);
    std::vector<WpInst> insts = wp_build_instances(hits);

    std::string out; char b[2048];
    std::snprintf(b, sizeof(b), "world_probe=v3 module_base=0x%llx scanned=0x%llx hits=%llu recorded=%llu\n",
                  (unsigned long long)reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)), (unsigned long long)scanned,
                  (unsigned long long)total_hits, (unsigned long long)insts.size());
    out += b;
    out += "target_counts=";
    const char* names[] = {"BasePart","Part","MeshPart","SpawnLocation","Seat"};
    for (int i = 0; i < 5; ++i) { std::snprintf(b, sizeof(b), "%s:%llu ", names[i], (unsigned long long)hit_counts[i]); out += b; }
    out += "\n";

    // Resolved instance offset distribution.
    {
        int offc[8] = {0,0,0,0,0,0,0,0};
        for (const auto& c : insts) {
            int idx = (c.instance_off - 0x80) / 8;
            if (idx >= 0 && idx < 8) offc[idx]++;
        }
        out += "instance_offset_distribution=";
        for (int i = 0; i < 8; ++i) {
            char bb[64]; std::snprintf(bb, sizeof(bb), "0x%x:%d ", 0x80 + i*8, offc[i]); out += bb;
        }
        out += "\n";
    }
    // First few instances and class names.
    out += "\nfirst_instances:\n";
    size_t shown = 0;
    for (const auto& c : insts) {
        if (shown >= 8) break;
        std::snprintf(b, sizeof(b), "  instance=%s class_hit=%s class_ptr=%s class_name=%s\n",
                      hex_ptr(reinterpret_cast<void*>(c.instance)).c_str(),
                      hex_ptr(reinterpret_cast<void*>(c.hit)).c_str(),
                      hex_ptr(reinterpret_cast<void*>(c.cls)).c_str(),
                      c.clsname.empty() ? "(none)" : c.clsname.c_str());
        out += b;
        ++shown;
    }

    // Stride layout: print qwords for first two instances.
    out += "\nstride_layout (qwords at instance+off, first two instances):\n";
    for (size_t si = 0; si < 2 && si < insts.size(); ++si) {
        std::snprintf(b, sizeof(b), "  instance_%llu=%s\n", (unsigned long long)si, hex_ptr(reinterpret_cast<void*>(insts[si].instance)).c_str());
        out += b;
        for (size_t off = 0; off < 0x160; off += 8) {
            uint64_t v = 0;
            if (wp_rpm(insts[si].instance + off, &v, 8)) {
                std::snprintf(b, sizeof(b), "    +0x%03llx %s\n", (unsigned long long)off, hex_ptr(reinterpret_cast<void*>(v)).c_str());
                out += b;
            } else {
                std::snprintf(b, sizeof(b), "    +0x%03llx (unreadable)\n", (unsigned long long)off);
                out += b;
            }
        }
    }

    // First 20 part names in a row.
    out += "\nfirst_20_names:\n";
    size_t nshown = 0;
    for (const auto& c : insts) {
        if (nshown >= 20) break;
        if (c.name.empty()) continue;
        std::snprintf(b, sizeof(b), "  %llu instance=%s nameptr=0x%llx namelen=%llu name=%s\n",
                      (unsigned long long)nshown, hex_ptr(reinterpret_cast<void*>(c.instance)).c_str(),
                      (unsigned long long)c.nameptr, (unsigned long long)c.namelen, c.name.c_str());
        out += b;
        ++nshown;
    }

    // Select first instance with readable Name.
    WpInst best;
    bool have = false;
    for (const auto& c : insts) {
        if (!c.name.empty()) { best = c; have = true; break; }
    }
    if (have) {
        // Fields.
        uint64_t v0 = 0, v8 = 0, v98 = 0;
        wp_rpm(best.instance, &v0, 8);
        wp_rpm(best.instance + 8, &v8, 8);
        wp_rpm(best.instance + 0x98, &v98, 8);
        out += "\nselected:\n";
        std::snprintf(b, sizeof(b), "  instance=%s class_hit=%s class_ptr=%s class_name=%s\n",
                      hex_ptr(reinterpret_cast<void*>(best.instance)).c_str(),
                      hex_ptr(reinterpret_cast<void*>(best.hit)).c_str(),
                      hex_ptr(reinterpret_cast<void*>(best.cls)).c_str(),
                      best.clsname.empty() ? "(none)" : best.clsname.c_str());
        out += b;
        std::snprintf(b, sizeof(b), "  [instance+0x000]=%s\n", hex_ptr(reinterpret_cast<void*>(v0)).c_str()); out += b;
        std::snprintf(b, sizeof(b), "  [instance+0x008]=%s\n", hex_ptr(reinterpret_cast<void*>(v8)).c_str()); out += b;
        std::snprintf(b, sizeof(b), "  [instance+0x098]=%s\n", hex_ptr(reinterpret_cast<void*>(v98)).c_str()); out += b;
        out += "  hex_dump_0x120:\n";
        uint8_t raw[0x120];
        if (wp_rpm(best.instance, raw, sizeof(raw))) {
            for (size_t i = 0; i < sizeof(raw); i += 16) {
                std::string hx = wp_hex(raw + i, 16);
                char asc[17];
                for (size_t j = 0; j < 16; ++j) { uint8_t ch = raw[i + j]; asc[j] = (ch >= 0x20 && ch <= 0x7e) ? static_cast<char>(ch) : '.'; }
                asc[16] = 0;
                std::snprintf(b, sizeof(b), "    +0x%03llx %s |%s|\n", (unsigned long long)i, hx.c_str(), asc);
                out += b;
            }
        } else {
            out += "    (unreadable)\n";
        }

        // Double read one second apart.
        std::string n1, nh1, n2, nh2; uint64_t p1 = 0, l1 = 0, p2 = 0, l2 = 0;
        bool ok1 = wp_read_rust_string(best.instance, &n1, &nh1, &p1, &l1);
        Sleep(1000);
        bool ok2 = wp_read_rust_string(best.instance, &n2, &nh2, &p2, &l2);
        out += "\ndouble_read:\n";
        std::snprintf(b, sizeof(b), "  read1 ok=%d nameptr=0x%llx namelen=%llu name=%s name_hex=[%s]\n",
                      ok1 ? 1 : 0, (unsigned long long)p1, (unsigned long long)l1, n1.c_str(), nh1.c_str()); out += b;
        std::snprintf(b, sizeof(b), "  read2 ok=%d nameptr=0x%llx namelen=%llu name=%s name_hex=[%s]\n",
                      ok2 ? 1 : 0, (unsigned long long)p2, (unsigned long long)l2, n2.c_str(), nh2.c_str()); out += b;
        std::snprintf(b, sizeof(b), "  stable_name=%d\n", (ok1 && ok2 && n1 == n2 && p1 == p2 && l1 == l2) ? 1 : 0); out += b;
    } else {
        out += "\nselected=(none) no instance with readable Name\n";
    }

    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"world_probe.txt"), out);
    return out;
}

std::string dump_parts(const std::wstring& dir) {
    uint64_t hit_counts[5] = {0,0,0,0,0};
    uint64_t scanned = 0, total_hits = 0;
    std::vector<WpHit> hits = wp_collect_hits(hit_counts, &scanned, &total_hits);
    std::vector<WpInst> insts = wp_build_instances(hits);
    std::string out; char b[512];
    std::snprintf(b, sizeof(b), "parts_dump_count=%llu (first 200)\n", (unsigned long long)std::min<size_t>(200, insts.size()));
    out += b;
    size_t n = 0;
    for (const auto& c : insts) {
        if (n >= 200) break;
        std::snprintf(b, sizeof(b), "%llu addr=%s class=%s name=%s\n",
                      (unsigned long long)n,
                      hex_ptr(reinterpret_cast<void*>(c.instance)).c_str(),
                      c.clsname.empty() ? "(none)" : c.clsname.c_str(),
                      c.name.empty() ? "(none)" : c.name.c_str());
        out += b;
        ++n;
    }
    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"parts_dump.txt"), out);
    return out;
}

bool consume_dump_parts_trigger(const std::wstring& dir) {
    std::wstring p = vxipc::path_in_dir(dir, L"dump_parts.trigger");
    if (!vxipc::file_exists(p)) return false;
    vxipc::delete_file(p);
    return true;
}


}  // namespace vxb
