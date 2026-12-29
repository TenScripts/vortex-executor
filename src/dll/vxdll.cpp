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
    unsigned long long timeout_count = 0;
    bool last_ok = true;
    double last_ms = 0.0;
    std::string last_error;

    // Mark ready FIRST so the injector sees a heartbeat even if the
    // diagnostic scan takes a while.  Scan runs afterwards (bounded).
    write_status(dir, "ready", runs, last_seq, last_ok, last_ms, timeout_count, last_error);
    unsigned long long last_status_tick = GetTickCount64();

    // Run one diagnostic scan at startup. The scan uses safe probes only.
    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"scan.started"), "1");
    {
        vxb::ScanResult sr = vxb::scan();
        vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"scan.done"), "1");
        vxb::write_diag(dir, sr, GetCurrentProcessId());
        vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"diag.written"), "1");
    }

    // Offset bootstrap: read diag.txt next to VxDll.dll if present.
    {
        wchar_t modpath[MAX_PATH]; modpath[0] = 0;
        if (g_module && GetModuleFileNameW(g_module, modpath, MAX_PATH)) {
            std::wstring mp = modpath;
            size_t slash = mp.find_last_of(L"\\/");
            std::wstring dll_dir = (slash == std::wstring::npos) ? L"." : mp.substr(0, slash);
            std::wstring diag_w = dll_dir + L"\\diag.txt";
            int n = WideCharToMultiByte(CP_UTF8, 0, diag_w.c_str(), -1, nullptr, 0, nullptr, nullptr);
            std::string diag_path;
            if (n > 0) { diag_path.resize(n - 1); WideCharToMultiByte(CP_UTF8, 0, diag_w.c_str(), -1, diag_path.data(), n, nullptr, nullptr); }
            vxb::OffsetTable ot;
            bool loaded = !diag_path.empty() && vxb::load_diag(diag_path, ot);
            bool all_required = loaded && ot.game_ptr && ot.players_ptr && ot.local_player_ptr && ot.character_ptr && ot.humanoid_ptr && ot.walkspeed != 0.0;
            std::string msg;
            if (all_required) msg = "real tree enabled (diag.txt loaded)\n";
            else if (loaded) msg = "fake tree kept: diag.txt missing required keys\n";
            else msg = "fake tree kept: no diag.txt next to VxDll.dll\n";
            vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"real_tree.txt"), msg);
        }
    }

    // Publish hook buffer metadata (buffer not yet capturing until enabled).
    vxb::publish_hook_meta(dir);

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
                } else if (script.find("-- vx_world_probe") != std::string::npos) {
                    result.ok = true;
                    result.output = vxb::world_probe(dir);
                    result.timed_out = false;
                    result.elapsed_ms = 0.0;
                    last_error = "";
                } else {
                    result = engine.execute(script, "=vortex", 15000);
                    last_error = result.ok ? "" : "script error";
                }
                if (result.timed_out) ++timeout_count;
                ++runs;
                last_ok = result.ok;
                last_ms = result.elapsed_ms;
                // Write status BEFORE out.txt so a client that sees the result
                // also sees a fresh heartbeat. This avoids the recover race in
                // tests/ipc_test.ps1 ("worker recovers after a timeout").
                write_status(dir, "ready", runs, last_seq, last_ok, last_ms, timeout_count, last_error);
                last_status_tick = GetTickCount64();

                vxipc::write_file_atomic(out_path, vxipc::make_output(seq, result.ok, result.output));
            }
        }

        unsigned long long now = GetTickCount64();
        if (now - last_status_tick >= 400) {
            write_status(dir, "ready", runs, last_seq, last_ok, last_ms, timeout_count, last_error);
            last_status_tick = now;
        }

        // On-demand diagnostic: VxRun.exe --diag writes diag.trigger; we scan
        // again and overwrite diag.txt.
        if (vxb::consume_diag_trigger(dir)) {
            vxb::ScanResult sr = vxb::scan();
            vxb::write_diag(dir, sr, GetCurrentProcessId());
        }

        // On-demand Lua dump: VxRun.exe --dump-lua writes dump_lua.trigger;
        // we scan and write dump_lua.txt.
        if (vxb::consume_dump_lua_trigger(dir)) {
            std::string dump = vxb::dump_lua();
            vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"dump_lua.txt"), dump);
        }

        // On-demand hook self test is handled after the hook toggle below,
        // so a hook.self_test present at load time is left untouched until
        // the hook has actually been enabled.

        // On-demand RIP sampler: VxRun.exe --sample-rip writes sample.trigger.
        {
            std::wstring sp = vxipc::path_in_dir(dir, L"sample.trigger");
            if (vxipc::file_exists(sp)) {
                vxipc::delete_file(sp);
                vxb::sample_rip_histogram(dir, 40, 500);
                vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"sample.done"), "1");
            }
        }

        // On-demand hook dump: VxRun.exe --dump-hook writes dump_hook.trigger;
        // we write dump_hook.txt.
        if (vxb::consume_dump_hook_trigger(dir)) {
            std::string dump = vxb::dump_hook();
            vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"dump_hook.txt"), dump);
        }

        // On-demand parts dump: VxRun.exe --dump-parts writes dump_parts.trigger;
        // we write parts_dump.txt.
        if (vxb::consume_dump_parts_trigger(dir)) {
            std::string dump = vxb::dump_parts(dir);
            vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"parts_dump.txt"), dump);
        }

        // Hook toggle: VxRun --enable-hook / --disable-hook.
        {
            int ht = vxb::consume_hook_toggle(dir);
            if (ht == 1) {
                HMODULE mod = GetModuleHandleW(nullptr);
                std::string before = hex24(reinterpret_cast<uintptr_t>(mod) + 0x2321420);
                std::string prop_before = hex24(reinterpret_cast<uintptr_t>(mod) + 0x23ffd00);
                if (!vxb::instance_hook_installed()) {
                    vxb::install_instance_hook(reinterpret_cast<uintptr_t>(mod));
                }
                if (!vxb::property_hook_installed()) {
                    vxb::install_property_hook(reinterpret_cast<uintptr_t>(mod));
                }
                vxb::set_instance_hook_enabled(true);
                vxb::set_property_hook_enabled(true);
                vxb::publish_hook_meta(dir);
                std::string after = hex24(reinterpret_cast<uintptr_t>(mod) + 0x2321420);
                std::string prop_after = hex24(reinterpret_cast<uintptr_t>(mod) + 0x23ffd00);
                vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"hook_patch.txt"),
                                         "guard_before=" + before + "\nguard_after=" + after + "\n"
                                         "prop_before=" + prop_before + "\nprop_after=" + prop_after + "\n");
            } else if (ht == -1) {
                vxb::set_instance_hook_enabled(false);
                vxb::set_property_hook_enabled(false);
                vxb::uninstall_instance_hook();
                vxb::uninstall_property_hook();
                vxb::publish_hook_meta(dir);
            }
        }

        // On-demand hook self test: handled only when the hook is enabled,
        // and only after the hook toggle above has been processed, so a
        // hook.self_test file that exists at load time is left in place
        // until the hook is actually enabled.
        {
            std::wstring st_path = vxipc::path_in_dir(dir, L"hook.self_test");
            if (vxipc::file_exists(st_path) && vxb::instance_hook_enabled()) {
                vxipc::delete_file(st_path);
                std::string st_out = hook_self_test_run();
                st_out += "self_test_hook_enabled=" + std::string(vxb::instance_hook_enabled() ? "1" : "0") + "\n";
                vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"hook_self_test.txt"), st_out);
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
