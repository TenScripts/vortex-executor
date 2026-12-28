// VxInjector.exe - command line injector for VxDll.dll.
//
// Usage:
//   VxInjector.exe [--process Vortex.exe] [--pid N] [--dll path] [--wait seconds]
//
// Default process is Vortex.exe, default DLL is VxDll.dll next to this exe.

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "injector_core.h"
#include "../common/vx_ipc.h"

namespace {

void print_usage() {
    std::cout << "Usage: VxInjector.exe [--process Vortex.exe] [--pid N] [--dll path] [--wait seconds]\n";
}

bool parse_number(const std::wstring& text, unsigned long long* out) {
    wchar_t* end = nullptr;
    unsigned long long v = wcstoull(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != 0) return false;
    *out = v;
    return true;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    std::wstring process_name = L"Vortex.exe";
    std::wstring dll_path;
    DWORD pid = 0;
    unsigned wait_seconds = 10;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        auto next = [&](std::wstring* out) -> bool {
            if (i + 1 >= argc) return false;
            *out = argv[++i];
            return true;
        };
        if (arg == L"--help" || arg == L"-h" || arg == L"/?") {
            print_usage();
            return 0;
        } else if (arg == L"--process" || arg == L"-p") {
            if (!next(&process_name)) { print_usage(); return 2; }
        } else if (arg == L"--pid") {
            std::wstring value;
            unsigned long long v = 0;
            if (!next(&value) || !parse_number(value, &v) || v == 0 || v > 0xFFFFFFFFull) {
                std::cerr << "Invalid --pid\n";
                return 2;
            }
            pid = static_cast<DWORD>(v);
        } else if (arg == L"--dll" || arg == L"-d") {
            if (!next(&dll_path)) { print_usage(); return 2; }
        } else if (arg == L"--wait") {
            std::wstring value;
            unsigned long long v = 0;
            if (!next(&value) || !parse_number(value, &v) || v > 120) {
                std::cerr << "Invalid --wait\n";
                return 2;
            }
            wait_seconds = static_cast<unsigned>(v);
        } else {
            std::cerr << "Unknown argument\n";
            print_usage();
            return 2;
        }
    }

    if (dll_path.empty()) dll_path = vxinject::executable_directory() + L"\\VxDll.dll";

    std::string warning;
    if (!vxinject::enable_debug_privilege(&warning) && !warning.empty()) {
        std::cout << "note: " << warning << "\n";
    }

    if (pid == 0) {
        ULONGLONG start = GetTickCount64();
        for (;;) {
            pid = vxinject::find_process(process_name);
            if (pid != 0) break;
            if (GetTickCount64() - start >= static_cast<ULONGLONG>(wait_seconds) * 1000ull) break;
            Sleep(100);
        }
        if (pid == 0) {
            std::wcerr << L"ERROR: process not found: " << process_name << L"\n";
            return 4;
        }
    }

    std::vector<unsigned char> dll;
    std::string error;
    if (!vxinject::read_file_bytes(dll_path, &dll, &error)) {
        std::cerr << "ERROR: " << error << "\n";
        return 5;
    }

    // If a live worker is already here, do not inject a second copy.
    vxipc::Status existing = vxipc::read_status(pid);
    if (vxipc::status_fresh(existing)) {
        std::cout << "ALREADY_ATTACHED pid=" << pid << " version=" << existing.version
                  << " runs=" << existing.runs << "\n";
        return 0;
    }

    if (!vxinject::manual_map(pid, dll, &error)) {
        std::cerr << "ERROR: " << error << "\n";
        return 6;
    }

    std::cout << "MAPPED pid=" << pid << " dll=" << dll.size() << " bytes\n";

    // Wait for the worker heartbeat so callers get a definite result.
    ULONGLONG start = GetTickCount64();
    while (GetTickCount64() - start < 7000) {
        vxipc::Status st = vxipc::read_status(pid);
        if (vxipc::status_fresh(st)) {
            std::cout << "INJECT_OK pid=" << pid << " executor=" << st.executor
                      << " version=" << st.version << " target=" << st.target
                      << " dll_base=" << st.dll_base << " runs=" << st.runs << "\n";
            return 0;
        }
        Sleep(50);
    }

    std::cerr << "ERROR: DLL entry point ran but no worker heartbeat arrived (status.txt missing or stale)\n";
    return 7;
}
