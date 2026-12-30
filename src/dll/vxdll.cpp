// VxDll.dll - injected into Vortex.exe (or VxTestTarget.exe for tests).
//
// The DLL is manual mapped because Vortex enables the binary-signature process
// mitigation.  DllMain starts one worker thread.  The worker owns a separate
// Luau state with the executor environment, polls the per-process IPC folder and
// runs scripts there.  It never calls into Vortex's own Luau state.

#define _WIN32_WINNT 0x0A00
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>

#include "vx_engine.h"
#include "../common/vx_ipc.h"
#include "vx_bridge.h"
#include "vx_players.h"
#include "vx_offsets.h"

#ifndef VX_VERSION_STRING
#define VX_VERSION_STRING "0.1.0"
#endif
#ifndef VX_TARGET_VERSION
#define VX_TARGET_VERSION "0.12.0"
#endif

namespace {

HMODULE g_module = nullptr;

// A manual-mapped image is not in the loader's module list, so the Windows
// unwinder cannot find its .pdata entries.  Both C++ exceptions and the
// setjmp/longjmp path of Luau need those entries.  Register them once from
// DllMain.  A normally loaded copy (for diagnostics) is already registered.
void register_unwind_tables(HMODULE mod) {
    HMODULE known = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&register_unwind_tables), &known) &&
        known == mod) {
        return;
    }
    unsigned char* base = reinterpret_cast<unsigned char*>(mod);
    const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return;
    const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (dir.VirtualAddress == 0 || dir.Size < sizeof(RUNTIME_FUNCTION)) return;
    PRUNTIME_FUNCTION table = reinterpret_cast<PRUNTIME_FUNCTION>(base + dir.VirtualAddress);
    RtlAddFunctionTable(table, dir.Size / sizeof(RUNTIME_FUNCTION), reinterpret_cast<DWORD64>(mod));
}

std::string hex_ptr(const void* p) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p)));
    return buf;
}

// --- hook self test helpers ------------------------------------------------
std::string hex24(uintptr_t addr) {
    unsigned char raw[24];
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), raw, sizeof(raw), &got) ||
        got != sizeof(raw)) {
        return std::string("(unreadable)");
    }
    std::string s;
    char h[4];
    for (int i = 0; i < 24; ++i) {
        std::snprintf(h, sizeof(h), "%02x", raw[i]);
        s += h;
        if (i + 1 < 24) s += " ";
    }
    return s;
}

// No C++ objects in this function: MSVC rejects __try in a function that
// needs object unwinding (C2712).
int guarded_guard_call(void* i0, void* i1, void* i2, void* i3) {
    HMODULE mod = GetModuleHandleW(nullptr);
    uintptr_t target = reinterpret_cast<uintptr_t>(mod) + 0x2321420;
    typedef void(__fastcall *GuardFn)(void*, void*, void*, void*);
    GuardFn fn = reinterpret_cast<GuardFn>(target);
    __try {
        fn(i0, i1, i2, i3);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return static_cast<int>(GetExceptionCode());
    }
}

std::string hook_self_test_run() {
    std::string out;
    HMODULE mod = GetModuleHandleW(nullptr);
    uintptr_t target = reinterpret_cast<uintptr_t>(mod) + 0x2321420;
    out += "guard_bytes=" + hex24(target) + "\n";
    unsigned char buf[64];
    std::memset(buf, 0, sizeof(buf));
    void* insts[3];
    insts[0] = nullptr;
    insts[1] = reinterpret_cast<void*>(static_cast<uintptr_t>(0x10));
    insts[2] = buf;
    for (int i = 0; i < 3; ++i) {
        int code = guarded_guard_call(insts[i], nullptr, nullptr, nullptr);
        char b[80];
        if (code == 0) {
            std::snprintf(b, sizeof(b), "self_test[%d]=ok\n", i);
        } else {
            std::snprintf(b, sizeof(b), "self_test[%d]=exception 0x%x\n", i,
                          static_cast<unsigned int>(code));
        }
        out += b;
    }
    out += vxb::dump_hook();
    return out;
}
// --- end hook self test helpers --------------------------------------------

void write_status(const std::wstring& dir, const char* state, unsigned long long runs,
                  unsigned long long last_seq, bool last_ok, double last_ms,
                  unsigned long long timeout_count, const std::string& last_error) {
    std::string s;
    s += "executor=Vortex\n";
    s += "version=" VX_VERSION_STRING "\n";
    s += "target=" VX_TARGET_VERSION "\n";
    s += "pid=" + std::to_string(pid)  + "\n";
    s += "runs=" + std::to_string(runs) + "\n";
    s += "last_seq=" + std::to_string(last_seq)  + "\n";
    s += "last_ok=" + std::to_string(static_cast<int>(last_ok)) + "\n";
    s += "last_ms=" + std::to_string(last_ms, 3) + "\n";
    s += "timeout_count=" + std::to_string(timeout_count) + "\n";
    s += "last_error=" + last_error + "\n";
    std::string state_file = std::string("running