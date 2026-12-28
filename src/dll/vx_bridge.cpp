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

// Read PE SizeOfImage from a module base.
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

// Candidate self-referential offsets in global_State that may point back to L.
// 0.11.3 used 0x2f8.  0.12.0 has a larger global_State (0x6f8); the field
// may have moved, so several offsets are tried and reported.
const size_t kCandidateGlobalOffsets[] = { 0x2f8, 0x300, 0x308, 0x310, 0x318, 0x320 };

}  // namespace

ScanResult scan() {
    ScanResult r;

    HMODULE mod = GetModuleHandleW(nullptr);  // host process (Vortex.exe)
    r.module_base = mod;
    r.module_size = module_size(mod);

    // Scan the module image for lua_State candidates.  A lua_State in 0.12.0
    // has status in {0,1,6} at +0x03, a non-null ci at +0x20 and base_ci at
    // +0x40, and global_State at +0x18 that points back to L at one of the
    // candidate offsets.
    if (mod && r.module_size > 0) {
        const unsigned char* base = reinterpret_cast<const unsigned char*>(mod);
        size_t best_conf = 0;
        void* best_L = nullptr;
        // Walk pointer-aligned slots in the image's readable pages.
        for (size_t off = 0; off + sizeof(void*) <= r.module_size; off += sizeof(void*)) {
            void* cand = nullptr;
            if (!vxprobe::read_ptr(base + off, 0, &cand)) continue;
            if (!cand) continue;
            // cand must be readable and inside the process (not in the module necessarily)
            if (!vxprobe::readable(cand, 0x80)) continue;

            void* ci = nullptr;
            void* base_ci = nullptr;
            void* g = nullptr;
            if (!vxprobe::read_ptr(cand, 0x18, &g)) continue;
            if (!g || !vxprobe::readable(g, 0x700)) continue;
            if (!vxprobe::read_ptr(cand, 0x20, &ci)) continue;
            if (!vxprobe::read_ptr(cand, 0x40, &base_ci)) continue;
            if (!ci || !base_ci) continue;

            // status check
            uint8_t st = 0;
            {
                // read byte
                if (!vxprobe::readable(static_cast<const char*>(cand) + 3, 1)) continue;
                __try { st = *reinterpret_cast<const unsigned char*>(static_cast<const char*>(cand) + 3); }
                __except (EXCEPTION_EXECUTE_HANDLER) { continue; }
            }
            if (st != 0 && st != 1 && st != 6) continue;

            // self-reference check
            bool selfref = false;
            for (size_t goff : kCandidateGlobalOffsets) {
                void* back = nullptr;
                if (vxprobe::read_ptr(g, goff, &back) && back == cand) { selfref = true; break; }
            }
            if (!selfref) continue;

            // confidence: selfref + status ok
            int conf = 60;
            if (ci == base_ci) conf += 10;  // main thread
            if (conf > static_cast<int>(best_conf)) {
                best_conf = conf;
                best_L = cand;
            }
        }
        if (best_L) {
            r.lua_state_candidate = best_L;
            r.lua_state_confidence = static_cast<int>(best_conf);
            r.reason = "lua_State candidate found via self-referential scan";
        } else {
            r.reason = "no lua_State candidate found by self-referential scan";
        }
    } else {
        r.reason = "host module not readable";
    }

    // game/players/etc. are not resolved in this build; report not-found so the
    // fallback stays in place.  Static evidence is recorded below.
    r.game_confidence = 0;
    r.players_confidence = 0;
    r.local_player_confidence = 0;
    r.character_confidence = 0;
    r.humanoid_confidence = 0;
    r.walkspeed_confidence = 0;

    // Evidence block
    char buf[256];
    std::snprintf(buf, sizeof(buf), "module_base=%s module_size=0x%llx", hex_ptr(r.module_base).c_str(),
                  static_cast<unsigned long long>(r.module_size));
    r.evidence = buf;
    r.evidence += "\n";
    r.evidence += "lua_state_candidate=" + hex_ptr(r.lua_state_candidate) + " confidence=" + std::to_string(r.lua_state_confidence) + "\n";
    r.evidence += "static string cluster (instance names) RVA 0x59c2000..0x59c2600 (Players, Workspace, Humanoid, Character, WalkSpeed, LocalPlayer, DataModel)\n";
    r.evidence += "static lua_newstate RVA 0x5322f90 (prologue verified)\n";
    r.evidence += "static lua_resume RVA 0x5326330 (prologue verified)\n";
    r.evidence += "static 'instance access requires an active engine entry' RVA 0x7a128c0\n";

    return r;
}

std::string format_diag(const ScanResult& r, unsigned long pid) {
    std::string s;
    char buf[256];
    s += "vortex_executor_diag=1\n";
    s += "pid=" + std::to_string(pid) + "\n";
    s += "module_base=" + hex_ptr(r.module_base) + "\n";
    s += "module_size=0x" ; 
    std::snprintf(buf, sizeof(buf), "%llx", static_cast<unsigned long long>(r.module_size));
    s += buf; s += "\n";
    s += "lua_state_candidate=" + hex_ptr(r.lua_state_candidate) + " confidence=" + std::to_string(r.lua_state_confidence) + "\n";
    s += "game_ptr=" + hex_ptr(r.game_ptr) + " confidence=" + std::to_string(r.game_confidence) + "\n";
    s += "players_ptr=" + hex_ptr(r.players_ptr) + " confidence=" + std::to_string(r.players_confidence) + "\n";
    s += "local_player_ptr=" + hex_ptr(r.local_player_ptr) + " confidence=" + std::to_string(r.local_player_confidence) + "\n";
    s += "character_ptr=" + hex_ptr(r.character_ptr) + " confidence=" + std::to_string(r.character_confidence) + "\n";
    s += "humanoid_ptr=" + hex_ptr(r.humanoid_ptr) + " confidence=" + std::to_string(r.humanoid_confidence) + "\n";
    s += "walkspeed="; 
    std::snprintf(buf, sizeof(buf), "%.6g", r.walkspeed);
    s += buf; s += " ok=" + std::string(r.walkspeed_ok ? "1" : "0") + " confidence=" + std::to_string(r.walkspeed_confidence) + "\n";
    s += "reason=" + r.reason + "\n";
    s += "evidence:\n" + r.evidence + "\n";
    return s;
}

void write_diag(const std::wstring& dir, const ScanResult& r, unsigned long pid) {
    vxipc::ensure_dir(vxipc::temp_root());
    vxipc::ensure_dir(dir);
    // clear first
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