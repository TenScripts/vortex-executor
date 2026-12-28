// Real-game bridge for VxDll.dll.  All reads are probed; bad pointers are
// reported, never dereferenced unsafely.

#define _WIN32_WINNT 0x0A00
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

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

// Find a PE section by name; returns (rva, size) or (0,0).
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

const size_t kCandidateGlobalOffsets[] = { 0x2f8, 0x300, 0x308, 0x310, 0x318, 0x320, 0x328, 0x330 };

// Try to read a lua_State candidate at address `cand`. Returns confidence (0 if not).
int lua_state_confidence(const void* cand) {
    if (!vxprobe::readable(cand, 0x80)) return 0;
    void* ci = nullptr, *base_ci = nullptr, *g = nullptr;
    if (!vxprobe::read_ptr(cand, 0x18, &g)) return 0;
    if (!g || !vxprobe::readable(g, 0x340)) return 0;
    if (!vxprobe::read_ptr(cand, 0x20, &ci)) return 0;
    if (!vxprobe::read_ptr(cand, 0x40, &base_ci)) return 0;
    if (!ci || !base_ci) return 0;
    // status byte
    uint8_t st = 0;
    if (!vxprobe::readable(static_cast<const char*>(cand) + 3, 1)) return 0;
    __try { st = *reinterpret_cast<const unsigned char*>(static_cast<const char*>(cand) + 3); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    if (st != 0 && st != 1 && st != 6) return 0;
    // self-reference
    bool selfref = false;
    for (size_t goff : kCandidateGlobalOffsets) {
        void* back = nullptr;
        if (vxprobe::read_ptr(g, goff, &back) && back == cand) { selfref = true; break; }
    }
    if (!selfref) return 0;
    int conf = 60;
    if (ci == base_ci) conf += 10;
    return conf;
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

    // Scan .data section for lua_State candidates.
    size_t data_rva = 0, data_size = 0;
    section_info(mod, ".data", &data_rva, &data_size);
    const unsigned char* data_base = reinterpret_cast<const unsigned char*>(mod) + data_rva;

    void* best_L = nullptr;
    int best_conf = 0;
    int candidate_count = 0;
    // Bound the scan so it cannot hang the worker.  Vortex's .data section can
    // be tens of MB; cap at 2 MB of slots and pre-filter obvious non-pointers.
    const size_t kMaxScanBytes = 2 * 1024 * 1024;
    size_t scan_limit = data_size;
    if (scan_limit > kMaxScanBytes) scan_limit = kMaxScanBytes;
    if (data_size > 0) {
        for (size_t off = 0; off + sizeof(void*) <= scan_limit; off += sizeof(void*)) {
            void* cand = nullptr;
            if (!vxprobe::read_ptr(data_base + off, 0, &cand)) continue;
            if (!cand) continue;
            uintptr_t cv = reinterpret_cast<uintptr_t>(cand);
            if (cv < 0x100000ull) continue;
            if (cv & 0x7ull) continue;
            int conf = lua_state_confidence(cand);
            if (conf > 0) {
                ++candidate_count;
                if (conf > best_conf) {
                    best_conf = conf;
                    best_L = cand;
                }
            }
        }
    }
    // Fallback: scan only the first 1 MB of the image (not the whole 141 MB).
    if (!best_L) {
        const unsigned char* base = reinterpret_cast<const unsigned char*>(mod);
        size_t fb_limit = r.module_size;
        if (fb_limit > 1 * 1024 * 1024) fb_limit = 1 * 1024 * 1024;
        for (size_t off = 0; off + sizeof(void*) <= fb_limit; off += sizeof(void*)) {
            void* cand = nullptr;
            if (!vxprobe::read_ptr(base + off, 0, &cand)) continue;
            if (!cand) continue;
            uintptr_t cv = reinterpret_cast<uintptr_t>(cand);
            if (cv < 0x100000ull) continue;
            if (cv & 0x7ull) continue;
            int conf = lua_state_confidence(cand);
            if (conf > 0) {
                ++candidate_count;
                if (conf > best_conf) {
                    best_conf = conf;
                    best_L = cand;
                }
            }
        }
    }

    if (best_L) {
        r.lua_state_candidate = best_L;
        r.lua_state_confidence = best_conf;
        r.reason = "lua_State candidate found via self-referential scan";
    } else {
        r.reason = "no lua_State candidate found by self-referential scan";
    }

    // game/players/etc. not resolved; report not-found so fallback stays.
    r.game_confidence = 0;
    r.players_confidence = 0;
    r.local_player_confidence = 0;
    r.character_confidence = 0;
    r.humanoid_confidence = 0;
    r.walkspeed_confidence = 0;

    // Evidence
    char buf[256];
    std::snprintf(buf, sizeof(buf), "module_base=%s module_size=0x%llx data_section_rva=0x%llx data_section_size=0x%llx",
                  hex_ptr(r.module_base).c_str(), static_cast<unsigned long long>(r.module_size),
                  static_cast<unsigned long long>(data_rva), static_cast<unsigned long long>(data_size));
    r.evidence = buf;
    r.evidence += "\n";
    r.evidence += "lua_state_candidates=" + std::to_string(candidate_count) + "\n";
    r.evidence += "lua_state_candidate=" + hex_ptr(r.lua_state_candidate) + " confidence=" + std::to_string(r.lua_state_confidence) + "\n";

    // Verify static RVAs at runtime (readable memory).
    auto check_rva = [&](const char* label, size_t rva, size_t nbytes) {
        void* addr = reinterpret_cast<unsigned char*>(mod) + rva;
        bool rd = vxprobe::readable(addr, nbytes);
        char b[128];
        std::snprintf(b, sizeof(b), "  %s RVA 0x%llx -> %s readable=%d", label, static_cast<unsigned long long>(rva),
                      hex_ptr(addr).c_str(), rd ? 1 : 0);
        r.evidence += b; r.evidence += "\n";
    };
    r.evidence += "static_rva_checks:\n";
    check_rva("lua_newstate", 0x5322f90, 16);
    check_rva("lua_resume", 0x5326330, 16);
    check_rva("instance_string_cluster", 0x59c2000, 16);
    check_rva("instance_access_guard_str", 0x7a128c0, 32);

    // Instance-name string cluster (static evidence).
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