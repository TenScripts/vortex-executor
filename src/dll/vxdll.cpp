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
#include <string>

#include "vx_engine.h"
#include "../common/vx_ipc.h"
#include "vx_bridge.h"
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

void write_status(const std::wstring& dir, const char* state, unsigned long long runs,
                  unsigned long long last_seq, bool last_ok, double last_ms,
                  unsigned long long timeout_count, const std::string& last_error) {
    std::string s;
    s += "executor=Vortex\n";
    s += "version=" VX_VERSION_STRING "\n";
    s += "target=" VX_TARGET_VERSION "\n";
    s += "pid=" + std::to_string(GetCurrentProcessId()) + "\n";
    s += "state=" + std::string(state) + "\n";
    s += "runs=" + std::to_string(runs) + "\n";
    s += "last_seq=" + std::to_string(last_seq) + "\n";
    s += std::string("last_ok=") + (last_ok ? "1" : "0") + "\n";
    {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%.2f", last_ms);
        s += "last_ms=" + std::string(buf) + "\n";
    }
    s += "timeouts=" + std::to_string(timeout_count) + "\n";
    s += "heartbeat_ms=" + std::to_string(GetTickCount64()) + "\n";
    s += "dll_base=" + hex_ptr(g_module) + "\n";
    s += "last_error=" + last_error + "\n";
    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"status.txt"), s);
}

DWORD WINAPI worker_thread(LPVOID) {
    // One worker per process.  Manual mapping twice must not create two states.
    std::wstring mutex_name = L"Local\\VortexExecWorker_" + std::to_wstring(GetCurrentProcessId());
    HANDLE mutex = CreateMutexW(nullptr, TRUE, mutex_name.c_str());
    if (!mutex) return 0;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return 0;
    }

    // Let a normal LoadLibrary (the test host) finish loader work before the
    // worker starts touching files and threads.  1.5 s is enough; the old 60 s
    // wait made VxDiag.ps1 time out before the first scan even started.
    Sleep(1500);

    const std::wstring dir = vxipc::dir_for_pid(GetCurrentProcessId());
    vxipc::ensure_dir(vxipc::temp_root());
    vxipc::ensure_dir(dir);

    // Remove stale request/result files from an older process that had this PID.
    vxipc::delete_file(vxipc::path_in_dir(dir, L"req.seq"));
    vxipc::delete_file(vxipc::path_in_dir(dir, L"req.txt"));
    vxipc::delete_file(vxipc::path_in_dir(dir, L"out.txt"));
    vxipc::delete_file(vxipc::path_in_dir(dir, L"status.txt"));

    vx::Engine engine;
    std::string init_error;
    if (!engine.init(&init_error)) {
        write_status(dir, "error", 0, 0, false, 0.0, 0, "engine init: " + init_error);
        ReleaseMutex(mutex);
        CloseHandle(mutex);
        return 0;
    }

    unsigned long long runs = 0;
    unsigned long long last_seq = 0;
    bool last_ok = false;
    double last_ms = 0;
    unsigned long long timeout_count = 0;
    std::string last_error;

    while (true) {
        Sleep(25);
        runs++;

        // On-demand diag: VxRun.exe --diag writes diag.trigger;
        // we scan and write diag.txt.
        if (vxb::consume_diag_trigger(dir)) {
            std::string sr = vxb::scan();
            vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"diag.txt"), sr);
        }

        // On-demand Lua dump: VxRun.exe --dump-lua writes dump_lua.trigger;
        // we scan and write dump_lua.txt.
        if (vxb::consume_dump_lua_trigger(dir)) {
            std::string dump = vxb::dump_lua();
            vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"dump_lua.txt"), dump);
        }

        // On-demand hook dump: VxRun.exe --dump-hook writes dump_hook.trigger;
        // we write dump_hook.txt.
        if (vxb::consume_dump_hook_trigger(dir)) {
            std::string dump = vxb::dump_hook();
            vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"dump_hook.txt"), dump);
        }

        // On-demand hook self-test: VxRun.exe --hook-self-test writes
        // hook.self_test trigger; we run self-test and write result.
        {
            std::wstring st_path = vxibc::path_in_dir(dir, L"hook.self_test");
            if (vxipc::file_exists(st_path)) {
                vxipc::delete_file(st_path);
                std::string result = vxb::run_self_test_hook();
                vxibc::write_file_atomic(vxipc::path_in_dir(dir, L"hook.self_test.txt"), result);
            }
        }

        // Hook toggle: VxRun.exe --enable-hook / --disable-hook.
        {
            int ht = vxb::consume_hook_toggle(dir);
            if (ht == 1) {
                if (!vxb::instance_hook_installed()) {
                    HMODULE mod = GetModuleHandleW(nullptr);
                    vxb::install_instance_hook(reinterpret_cast<uintptr_t>(mod));
                    vxb::install_lua_resume_hook(reinterpret_cast<uintptr_t>(mod));
                    vxb::install_luau_load_hook(reinterpret_cast<uintptr_t>(mod));
                }
                vxb::set_instance_hook_enabled(true);
                vxb::publish_hook_meta(dir);
            } else if (ht == -1) {
                vxb::set_instance_hook_enabled(false);
                vxb::uninstall_instance_hook();
                vxb::publish_hook_meta(dir);
            }
        }

        Sleep(25);
    }
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = hModule;
        register_unwind_tables(hModule);
        HANDLE thread = CreateThread(nullptr, 0, worker_thread, nullptr, 0, nullptr);
        if (thread) CloseHandle(thread);
    }
    return TRUE;
}