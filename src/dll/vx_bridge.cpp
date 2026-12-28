// Real-game bridge for VxDll.dll.  All reads are probed; bad pointers are
// reported, never dereferenced unsafely.

#define _WIN32_WINNT 0x0A00
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>

#include "vx_bridge.h"
#include "../common/vx_probe.h"
#include "../common/vx_ipc.h"

namespace vxb {
namespace {

std::string hex_ptr(const void* p) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p)));
    return buf;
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

void section_info(HMODULE mod, const char* name, size_t* rva_out, size_t* size_out) {
    *rva_out = 0; *size_out = 0;
    if (!mod) return;
    __try {
        const unsigned char* base = reinterpret_cast<const unsigned char*>(mod);
        const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
        const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return;
        const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
            char sname[9] = {};
            std::memcpy(sname, sec[i].Name, 8);
            if (std::strcmp(sname, name) == 0) {
                *rva_out = sec[i].VirtualAddress;
                *size_out = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData;
                return;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

const size_t kCandidateGlobalOffsets[] = {
    0x2d0, 0x2d8, 0x2e0, 0x2e8, 0x2f0, 0x2f8, 0x300, 0x308,
    0x310, 0x318, 0x320, 0x328, 0x330, 0x338, 0x340
};

const size_t kLuaStateGlobalOffsets[] = { 0x10, 0x18, 0x20 };

int lua_state_confidence(const void* cand) {
    if (!vxprobe::readable(cand, 0x80)) return 0;
    uint8_t st = 0;
    if (!vxprobe::readable(static_cast<const char*>(cand) + 3, 1)) return 0;
    __try { st = *reinterpret_cast<const unsigned char*>(static_cast<const char*>(cand) + 3); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    if (st != 0 && st != 1 && st != 6) return 0;
    void* ci = nullptr, *base_ci = nullptr;
    if (!vxprobe::read_ptr(cand, 0x20, &ci)) return 0;
    if (!vxprobe::read_ptr(cand, 0x40, &base_ci)) return 0;
    if (!ci || !base_ci) return 0;
    uint32_t ncc = 0;
    if (vxprobe::read_u32(cand, 0x50, &ncc)) {
        if (ncc > 100000) return 0;
    }
    bool selfref = false;
    for (size_t goff : kLuaStateGlobalOffsets) {
        void* g = nullptr;
        if (!vxprobe::read_ptr(cand, goff, &g)) continue;
        if (!g || !vxprobe::readable(g, 0x348)) continue;
        for (size_t boff : kCandidateGlobalOffsets) {
            void* back = nullptr;
            if (vxprobe::read_ptr(g, boff, &back) && back == cand) { selfref = true; break; }
        }
        if (selfref) break;
    }
    if (!selfref) return 0;
    int conf = 70;
    if (ci == base_ci) conf += 10;
    return conf;
}

std::string hex_dump(const void* p, size_t n) {
    if (!p || !vxprobe::readable(p, n)) return "(unreadable)";
    std::string out;
    const unsigned char* b = static_cast<const unsigned char*>(p);
    for (size_t i = 0; i < n; ++i) {
        if (i && (i % 16 == 0)) out += "\n";
        else if (i) out += " ";
        char c[4];
        std::snprintf(c, sizeof(c), "%02x", b[i]);
        out += c;
    }
    return out;
}

std::string read_str_at(const void* p) {
    if (!p) return "";
    char buf[64];
    size_t len = vxprobe::read_cstr(p, 0, buf, sizeof(buf));
    return std::string(buf, len);
}

const char* kInstanceNames[] = {
    "DataModel", "Players", "Workspace", "Humanoid", "Character",
    "WalkSpeed", "LocalPlayer", "Part", "Model", "Folder", nullptr
};

bool is_known_name(const char* s) {
    if (!s || !s[0]) return false;
    for (int i = 0; kInstanceNames[i]; ++i) {
        if (std::strcmp(s, kInstanceNames[i]) == 0) return true;
    }
    return false;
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

    const unsigned char* mod_base = reinterpret_cast<const unsigned char*>(mod);
    const void* cluster_base = mod_base + 0x59c2000;
    const void* cluster_end  = mod_base + 0x59c2600;

    ULONGLONG deadline = GetTickCount64() + 20000ULL;
    auto time_left = [&]() -> bool { return GetTickCount64() < deadline; };
    bool timed_out = false;

    struct LuaCand { void* addr; int conf; };
    std::vector<LuaCand> lua_cands;
    std::vector<void*> lua_seen;

    size_t regions_scanned = 0;
    size_t bytes_scanned = 0;
    size_t ptrs_checked = 0;
    size_t lua_hits = 0;

    unsigned char* cursor = nullptr;
    MEMORY_BASIC_INFORMATION mbi{};
    while (time_left()) {
        if (VirtualQuery(cursor, &mbi, sizeof(mbi)) == 0) break;
        size_t rsz = mbi.RegionSize ? mbi.RegionSize : 0x1000;
        bool committed = (mbi.State == MEM_COMMIT);
        DWORD prot = mbi.Protect;
        bool prot_ok = committed && prot != 0 &&
            !(prot & (PAGE_NOACCESS | PAGE_GUARD)) &&
            (prot & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ |
                     PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY | PAGE_WRITECOPY)) != 0;
        if (prot_ok) {
            const unsigned char* base = static_cast<const unsigned char*>(mbi.BaseAddress);
            uintptr_t start = reinterpret_cast<uintptr_t>(base);
            uintptr_t end = start + mbi.RegionSize;
            uintptr_t p = (start + 7) & ~7ULL;
            for (; p + 8 <= end && time_left(); p += 8, ++ptrs_checked) {
                void* val = nullptr;
                if (!vxprobe::readable(reinterpret_cast<void*>(p), 8)) break;
                __try { val = *reinterpret_cast<void* const*>(p); }
                __except (EXCEPTION_EXECUTE_HANDLER) { val = nullptr; }
                if (!val) continue;
                uintptr_t v = reinterpret_cast<uintptr_t>(val);
                if (v < 0x10000ULL || v > 0x7FFFFFFFFFFFULL) continue;
                if (v & 7ULL) continue;
                bool seen = false;
                for (void* s : lua_seen) if (s == val) { seen = true; break; }
                if (seen) continue;
                int c = lua_state_confidence(val);
                if (c > 0) {
                    lua_seen.push_back(val);
                    lua_cands.push_back({ val, c });
                    ++lua_hits;
                }
            }
            bytes_scanned += mbi.RegionSize;
        }
        cursor = reinterpret_cast<unsigned char*>(mbi.BaseAddress) + rsz;
        ++regions_scanned;
        if (reinterpret_cast<uintptr_t>(cursor) < reinterpret_cast<uintptr_t>(mbi.BaseAddress)) break;
    }
    if (!time_left()) timed_out = true;

    std::sort(lua_cands.begin(), lua_cands.end(), [](const LuaCand& a, const LuaCand& b) {
        return a.conf > b.conf;
    });

    if (!lua_cands.empty()) {
        r.lua_state_candidate = lua_cands[0].addr;
        r.lua_state_confidence = lua_cands[0].conf;
    } else {
        r.lua_state_candidate = nullptr;
        r.lua_state_confidence = 0;
    }

    // --- Instance name pointer hits ---
    struct NameHit { void* loc; void* strptr; const char* name; };
    std::vector<NameHit> name_hits;
    std::vector<void*> name_seen_locs;

    if (time_left()) {
        unsigned char* c2 = nullptr;
        MEMORY_BASIC_INFORMATION m2{};
        while (time_left()) {
            if (VirtualQuery(c2, &m2, sizeof(m2)) == 0) break;
            size_t rsz = m2.RegionSize ? m2.RegionSize : 0x1000;
            bool committed = (m2.State == MEM_COMMIT);
            DWORD prot = m2.Protect;
            bool prot_ok = committed && prot != 0 &&
                !(prot & (PAGE_NOACCESS | PAGE_GUARD)) &&
                (prot & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ |
                         PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY | PAGE_WRITECOPY)) != 0;
            if (prot_ok) {
                const unsigned char* base = static_cast<const unsigned char*>(m2.BaseAddress);
                uintptr_t start = reinterpret_cast<uintptr_t>(base);
                uintptr_t end = start + m2.RegionSize;
                uintptr_t p = (start + 7) & ~7ULL;
                for (; p + 8 <= end && time_left(); p += 8) {
                    void* val = nullptr;
                    if (!vxprobe::readable(reinterpret_cast<void*>(p), 8)) break;
                    __try { val = *reinterpret_cast<void* const*>(p); }
                    __except (EXCEPTION_EXECUTE_HANDLER) { val = nullptr; }
                    if (!val) continue;
                    uintptr_t v = reinterpret_cast<uintptr_t>(val);
                    if (v < reinterpret_cast<uintptr_t>(cluster_base) ||
                        v >= reinterpret_cast<uintptr_t>(cluster_end)) continue;
                    std::string s = read_str_at(val);
                    if (!is_known_name(s.c_str())) continue;
                    bool seen = false;
                    for (void* sl : name_seen_locs) if (sl == reinterpret_cast<void*>(p)) { seen = true; break; }
                    if (seen) continue;
                    name_seen_locs.push_back(reinterpret_cast<void*>(p));
                    // store name in a stable buffer by pushing a string copy? store pointer into static? use heap via new (leak ok for diag)
                    char* namebuf = new char[s.size() + 1];
                    std::memcpy(namebuf, s.c_str(), s.size() + 1);
                    name_hits.push_back({ reinterpret_cast<void*>(p), val, namebuf });
                }
            }
            c2 = reinterpret_cast<unsigned char*>(m2.BaseAddress) + rsz;
            if (reinterpret_cast<uintptr_t>(c2) < reinterpret_cast<uintptr_t>(m2.BaseAddress)) break;
        }
    }
    if (!time_left()) timed_out = true;

    struct InstCand { void* base; const char* name; size_t name_offset; int name_hits; };
    std::vector<InstCand> inst_cands;
    for (const auto& nh : name_hits) {
        uintptr_t loc = reinterpret_cast<uintptr_t>(nh.loc);
        void* base = reinterpret_cast<void*>(loc & ~31ULL);
        bool found = false;
        for (auto& ic : inst_cands) {
            if (ic.base == base) {
                ic.name_hits++;
                if (!ic.name) { ic.name = nh.name; ic.name_offset = loc - reinterpret_cast<uintptr_t>(base); }
                found = true; break;
            }
        }
        if (!found) {
            inst_cands.push_back({ base, nh.name, loc - reinterpret_cast<uintptr_t>(base), 1 });
        }
    }

    auto find_inst = [&](const char* want) -> void* {
        for (const auto& ic : inst_cands) {
            if (ic.name && std::strcmp(ic.name, want) == 0) return ic.base;
        }
        return nullptr;
    };

    void* game_p = find_inst("DataModel");
    void* players_p = find_inst("Players");
    void* local_player_p = find_inst("LocalPlayer");
    void* character_p = find_inst("Character");
    void* humanoid_p = find_inst("Humanoid");

    if (game_p) { r.game_ptr = game_p; r.game_confidence = 40; }
    if (players_p) { r.players_ptr = players_p; r.players_confidence = 40; }
    if (local_player_p) { r.local_player_ptr = local_player_p; r.local_player_confidence = 40; }
    if (character_p) { r.character_ptr = character_p; r.character_confidence = 40; }
    if (humanoid_p) { r.humanoid_ptr = humanoid_p; r.humanoid_confidence = 40; }

    if (humanoid_p && vxprobe::readable(humanoid_p, 512)) {
        for (size_t off = 0; off + 8 <= 512; off += 8) {
            uint64_t raw = 0;
            if (vxprobe::read_u64(humanoid_p, off, &raw)) {
                double d = 0;
                __try { d = *reinterpret_cast<const double*>(&raw); }
                __except (EXCEPTION_EXECUTE_HANDLER) { d = 0; }
                if (d == 16.0) {
                    r.walkspeed = 16.0;
                    r.walkspeed_ok = true;
                    r.walkspeed_confidence = 30;
                    break;
                }
            }
        }
    }

    if (lua_cands.empty() && name_hits.empty()) {
        r.reason = "no lua_State candidate passed strong self-reference check; no instance name hits";
    } else if (lua_cands.empty()) {
        r.reason = "instance name hits found but no lua_State candidate passed strong check";
    } else if (name_hits.empty()) {
        r.reason = "lua_State candidate found but no instance name hits";
    } else {
        r.reason = "scan complete: " + std::to_string(lua_cands.size()) + " lua_State candidate(s), " +
                   std::to_string(name_hits.size()) + " instance-name hit(s)";
    }
    if (timed_out) r.reason += " (time budget hit)";

    char buf[512];
    std::snprintf(buf, sizeof(buf),
        "module_base=%s module_size=0x%llx regions_scanned=%llu bytes_scanned=%llu ptrs_checked=%llu timed_out=%d",
        hex_ptr(r.module_base).c_str(), static_cast<unsigned long long>(r.module_size),
        (unsigned long long)regions_scanned, (unsigned long long)bytes_scanned,
        (unsigned long long)ptrs_checked, timed_out ? 1 : 0);
    r.evidence = buf;
    r.evidence += "\n";
    r.evidence += "lua_state_candidates=" + std::to_string(lua_cands.size()) + "\n";
    size_t topn = std::min<size_t>(lua_cands.size(), 10);
    for (size_t i = 0; i < topn; ++i) {
        r.evidence += "lua_state_candidate_" + std::to_string(i+1) + "=" + hex_ptr(lua_cands[i].addr) +
                      " confidence=" + std::to_string(lua_cands[i].conf) + "\n";
        r.evidence += "  bytes=" + hex_dump(lua_cands[i].addr, 64) + "\n";
        std::string s = read_str_at(lua_cands[i].addr);
        if (!s.empty()) r.evidence += "  str=" + s + "\n";
    }
    if (lua_cands.empty()) {
        r.evidence += "lua_state_candidate=0x0 confidence=0\n";
    }
    r.evidence += "lua_state_candidate=" + hex_ptr(r.lua_state_candidate) + " confidence=" + std::to_string(r.lua_state_confidence) + "\n";

    r.evidence += "instance_name_hits=" + std::to_string(name_hits.size()) + "\n";
    r.evidence += "instance_candidates=" + std::to_string(inst_cands.size()) + "\n";
    size_t topi = std::min<size_t>(inst_cands.size(), 20);
    for (size_t i = 0; i < topi; ++i) {
        char b[256];
        std::snprintf(b, sizeof(b), "inst_candidate_%lu base=%s name=%s name_offset=%lu hits=%d",
                      (unsigned long)(i+1), hex_ptr(inst_cands[i].base).c_str(),
                      inst_cands[i].name ? inst_cands[i].name : "(none)",
                      (unsigned long)inst_cands[i].name_offset, inst_cands[i].name_hits);
        r.evidence += b; r.evidence += "\n";
        r.evidence += "  bytes=" + hex_dump(inst_cands[i].base, 64) + "\n";
    }

    r.evidence += "game_ptr=" + hex_ptr(r.game_ptr) + " confidence=" + std::to_string(r.game_confidence) + "\n";
    r.evidence += "players_ptr=" + hex_ptr(r.players_ptr) + " confidence=" + std::to_string(r.players_confidence) + "\n";
    r.evidence += "local_player_ptr=" + hex_ptr(r.local_player_ptr) + " confidence=" + std::to_string(r.local_player_confidence) + "\n";
    r.evidence += "character_ptr=" + hex_ptr(r.character_ptr) + " confidence=" + std::to_string(r.character_confidence) + "\n";
    r.evidence += "humanoid_ptr=" + hex_ptr(r.humanoid_ptr) + " confidence=" + std::to_string(r.humanoid_confidence) + "\n";

    r.evidence += "static_rva_checks:\n";
    auto check_rva = [&](const char* label, size_t rva, size_t nbytes) {
        void* addr = reinterpret_cast<unsigned char*>(mod) + rva;
        bool rd = vxprobe::readable(addr, nbytes);
        char b[128];
        std::snprintf(b, sizeof(b), "  %s RVA 0x%llx -> %s readable=%d", label, (unsigned long long)rva,
                      hex_ptr(addr).c_str(), rd ? 1 : 0);
        r.evidence += b; r.evidence += "\n";
    };
    check_rva("lua_newstate", 0x5322f90, 16);
    check_rva("lua_resume", 0x5326330, 16);
    check_rva("instance_string_cluster", 0x59c2000, 16);
    check_rva("instance_access_guard_str", 0x7a128c0, 32);

    r.evidence += "static string cluster (instance names) RVA 0x59c2000..0x59c2600 (Players, Workspace, Humanoid, Character, WalkSpeed, LocalPlayer, DataModel)\n";
    r.evidence += "static lua_newstate RVA 0x5322f90 (prologue verified)\n";
    r.evidence += "static lua_resume RVA 0x5326330 (prologue verified)\n";
    r.evidence += "static 'instance access requires an active engine entry' RVA 0x7a128c0\n";
    r.evidence += "note: Vortex is a Rust/Bevy engine; instance layout and game root pointer require live validation.\n";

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
    s += "walkspeed="; s += buf; s += " ok=" + std::string(r.walkspeed_ok ? "1" : "0") + " confidence=" + std::to_string(r.walkspeed_confidence) + "\n";
    s += "reason=" + r.reason + "\n";
    s += "evidence:\n" + r.evidence + "\n";
    return s;
}

void write_diag(const std::wstring& dir, const ScanResult& r, unsigned long pid) {
    vxipc::ensure_dir(vxipc::temp_root());
    vxipc::ensure_dir(dir);
    vxipc::delete_file(vxipc::path_in_dir(dir, L"diag.txt"));
    std::string text = format_diag(r, pid);
    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"diag.txt"), text);
}

bool consume_diag_trigger(const std::wstring& dir) {
    std::wstring p = vxipc::path_in_dir(dir, L"diag.trigger");
    if (!vxipc::file_exists(p)) return false;
    vxipc::delete_file(p);
    return true;
}

}  // namespace vxb