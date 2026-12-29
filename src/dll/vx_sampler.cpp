// Thread RIP sampler for VxDll.  Samples every thread of the host process
// 40 times at 0.5 s, maps each RIP to its module RVA, and writes
// <dir>\rip_histogram.txt with the top 40 RVAs by count.

#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "../common/vx_ipc.h"
#include "vx_bridge.h"

namespace vxb {
namespace {

size_t module_size(uintptr_t base) {
    if (!base) return 0;
    const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return 0;
    const IMAGE_NT_HEADERS64* nt =
        reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    return nt->OptionalHeader.SizeOfImage;
}

uintptr_t main_base() {
    return reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
}

// Map an address to (module base, RVA).  Falls back to the main module.
uintptr_t map_rva(uintptr_t addr) {
    HMODULE hmod = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(addr), &hmod) &&
        hmod) {
        return addr - reinterpret_cast<uintptr_t>(hmod);
    }
    uintptr_t mb = main_base();
    return addr - mb;
}

struct ThreadCtx {
    DWORD tid;
    HANDLE handle;
};

void sample_once(std::map<uintptr_t, uint64_t>& counts, uint64_t& total) {
    DWORD pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    std::vector<ThreadCtx> threads;
    THREADENTRY32 te;
    te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) {
        do {
            if (te.dwSize >= FIELD_OFFSET(THREADENTRY32, th32OwnerProcessID) +
                                sizeof(te.th32OwnerProcessID) &&
                te.th32OwnerProcessID == pid) {
                HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                                          THREAD_QUERY_LIMITED_INFORMATION,
                                      FALSE, te.th32ThreadID);
                if (h) threads.push_back({te.th32ThreadID, h});
            }
            te.dwSize = sizeof(te);
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);

    for (auto& tc : threads) {
        if (tc.tid == GetCurrentThreadId()) {
            CloseHandle(tc.handle);
            continue;
        }
        if (SuspendThread(tc.handle) == static_cast<DWORD>(-1)) {
            CloseHandle(tc.handle);
            continue;
        }
        CONTEXT ctx;
        ZeroMemory(&ctx, sizeof(ctx));
        ctx.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(tc.handle, &ctx)) {
            uintptr_t rip = static_cast<uintptr_t>(ctx.Rip);
            if (rip) {
                counts[map_rva(rip)]++;
                total++;
            }
        }
        ResumeThread(tc.handle);
        CloseHandle(tc.handle);
    }
}

}  // namespace

void sample_rip_histogram(const std::wstring& dir, unsigned samples, unsigned interval_ms) {
    if (samples == 0) samples = 1;
    if (interval_ms == 0) interval_ms = 1;
    uintptr_t mb = main_base();
    size_t msz = module_size(mb);

    std::map<uintptr_t, uint64_t> counts;
    uint64_t total = 0;
    for (unsigned i = 0; i < samples; ++i) {
        sample_once(counts, total);
        if (i + 1 < samples) Sleep(interval_ms);
    }

    std::vector<std::pair<uintptr_t, uint64_t>> rows(counts.begin(), counts.end());
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
        if (a.second != b.second) return a.second > b.second;
        return a.first < b.first;
    });

    std::string out;
    char b[128];
    std::snprintf(b, sizeof(b), "# samples=%u interval_ms=%u threads_total=%llu main_base=0x%llx main_size=0x%llx\n",
                  samples, interval_ms, (unsigned long long)total,
                  (unsigned long long)mb, (unsigned long long)msz);
    out += b;
    for (size_t i = 0; i < rows.size() && i < 40; ++i) {
        std::snprintf(b, sizeof(b), "%llu rva=0x%llx\n",
                      (unsigned long long)rows[i].second,
                      (unsigned long long)rows[i].first);
        out += b;
    }
    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"rip_histogram.txt"), out);
}

}  // namespace vxb
