// VxDll.dll - injected into Vortex.exe (or VxTestTarget.exe for tests).
//
// The DLL is manual mapped because Vortex enables the binary-signature process
// mitigation.  DllMain starts one worker thread.  The worker owns a separate
// Luau state with the executor environment, polls the per-process IPC folder and
// runs scripts there.  It never calls into Vortex's own Luau state.

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <string>

#include "vx_engine.h"
#include "../common/vx_ipc.h"

#ifndef VX_VERSION_STRING
#define VX_VERSION_STRING "0.1.0"
#endif
#ifndef VX_TARGET_VERSION
#define VX_TARGET_VERSION "0.12.0"
#endif

namespace {

HMODULE g_module = nullptr;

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
    // worker starts touching files and threads.
    Sleep(60);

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
    unsigned long long timeout_count = 0;
    bool last_ok = true;
    double last_ms = 0.0;
    std::string last_error;

    write_status(dir, "ready", runs, last_seq, last_ok, last_ms, timeout_count, last_error);
    unsigned long long last_status_tick = GetTickCount64();

    const std::wstring seq_path = vxipc::path_in_dir(dir, L"req.seq");
    const std::wstring req_path = vxipc::path_in_dir(dir, L"req.txt");
    const std::wstring out_path = vxipc::path_in_dir(dir, L"out.txt");

    for (;;) {
        std::string seq_text;
        if (vxipc::read_file(seq_path, &seq_text, 128)) {
            unsigned long long seq = vxipc::parse_u64(seq_text);
            if (seq != 0 && seq != last_seq) {
                last_seq = seq;
                std::string script;
                bool read_ok = vxipc::read_file(req_path, &script, 4 * 1024 * 1024);
                vx::ExecResult result;
                if (!read_ok) {
                    result.ok = false;
                    result.output = "[error] could not read request file\n";
                    last_error = "could not read request file";
                } else {
                    result = engine.execute(script, "=vortex", 15000);
                    last_error = result.ok ? "" : "script error";
                }
                if (result.timed_out) ++timeout_count;
                ++runs;
                last_ok = result.ok;
                last_ms = result.elapsed_ms;
                vxipc::write_file_atomic(out_path, vxipc::make_output(seq, result.ok, result.output));

                // Write status immediately after a run as well as on the timer.
                write_status(dir, "ready", runs, last_seq, last_ok, last_ms, timeout_count, last_error);
                last_status_tick = GetTickCount64();
            }
        }

        unsigned long long now = GetTickCount64();
        if (now - last_status_tick >= 400) {
            write_status(dir, "ready", runs, last_seq, last_ok, last_ms, timeout_count, last_error);
            last_status_tick = now;
        }

        Sleep(25);
    }
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = hModule;
        HANDLE thread = CreateThread(nullptr, 0, worker_thread, nullptr, 0, nullptr);
        if (thread) CloseHandle(thread);
    }
    return TRUE;
}
