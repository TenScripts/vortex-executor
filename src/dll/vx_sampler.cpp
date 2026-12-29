// Thread RIP sampler for VxDll. Samples every thread of the host process
// 40 times at 0.5 s, maps each RIP to its module name and module-relative RVA.
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include "../common/vx_ipc.h"
#include "vx_bridge.h"
namespace vxb {
namespace {
size_t module_size(uintptr_t base) {
    if (!base) return 0;
    const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return 0;
    const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    return nt->OptionalHeader.SizeOfImage;
}
uintptr_t main_base() { return reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)); }
std::string narrow_ascii(const wchar_t* ws, size_t n) {
    if (!ws || n == 0) return "unknown";
    int need = WideCharToMultiByte(CP_ACP, 0, ws, static_cast<int>(n), nullptr, 0, nullptr, nullptr);
    if (need <= 0) return "unknown";
    std::string s(static_cast<size_t>(need), '\0');
    WideCharToMultiByte(CP_ACP, 0, ws, static_cast<int>(n), s.data(), need, nullptr, nullptr);
    while (!s.empty() && (s.back() == '\0' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    return s.empty() ? "unknown" : s;
}
std::string module_name_for(uintptr_t addr, uintptr_t* base_out) {
    HMODULE hmod = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(addr), &hmod) && hmod) {
        if (base_out) *base_out = reinterpret_cast<uintptr_t>(hmod);
        wchar_t path[MAX_PATH];
        DWORD n = GetModuleFileNameW(hmod, path, MAX_PATH);
        if (n > 0) {
            std::wstring ws(path, n);
            size_t slash = ws.find_last_of(L"\\/");
            if (slash != std::wstring::npos) ws = ws.substr(slash + 1);
            return narrow_ascii(ws.c_str(), ws.size());
        }
        return "module";
    }
    uintptr_t mb = main_base();
    if (base_out) *base_out = mb;
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n > 0) {
        std::wstring ws(path, n);
        size_t slash = ws.find_last_of(L"\\/");
        if (slash != std::wstring::npos) ws = ws.substr(slash + 1);
        return narrow_ascii(ws.c_str(), ws.size());
    }
    return "unknown";
}
struct ThreadCtx { DWORD tid; HANDLE handle; };
void sample_once(std::map<std::pair<std::string, uintptr_t>, uint64_t>& counts, uint64_t& total) {
    DWORD pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    std::vector<ThreadCtx> threads;
    THREADENTRY32 te; te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) {
        do {
            if (te.dwSize >= FIELD_OFFSET(THREADENTRY32, th32OwnerProcessID) + sizeof(te.th32OwnerProcessID) && te.th32OwnerProcessID == pid) {
                HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
                if (h) threads.push_back({te.th32ThreadID, h});
            }
            te.dwSize = sizeof(te);
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    for (auto& tc : threads) {
        if (tc.tid == GetCurrentThreadId()) { CloseHandle(tc.handle); continue; }
        if (SuspendThread(tc.handle) == static_cast<DWORD>(-1)) { CloseHandle(tc.handle); continue; }
        CONTEXT ctx; ZeroMemory(&ctx, sizeof(ctx)); ctx.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(tc.handle, &ctx)) {
            uintptr_t rip = static_cast<uintptr_t>(ctx.Rip);
            if (rip) {
                uintptr_t base = 0;
                std::string mod = module_name_for(rip, &base);
                uintptr_t rva = (base && rip >= base) ? (rip - base) : rip;
                counts[{mod, rva}]++;
                total++;
            }
        }
        ResumeThread(tc.handle); CloseHandle(tc.handle);
    }
}
}  // namespace
void sample_rip_histogram(const std::wstring& dir, unsigned samples, unsigned interval_ms) {
    if (samples == 0) samples = 1;
    if (interval_ms == 0) interval_ms = 1;
    uintptr_t mb = main_base();
    size_t msz = module_size(mb);
    std::string main_name = module_name_for(mb, nullptr);
    std::map<std::pair<std::string, uintptr_t>, uint64_t> counts;
    uint64_t total = 0;
    for (unsigned i = 0; i < samples; ++i) { sample_once(counts, total); if (i + 1 < samples) Sleep(interval_ms); }
    std::vector<std::pair<std::pair<std::string, uintptr_t>, uint64_t>> rows(counts.begin(), counts.end());
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
        if (a.second != b.second) return a.second > b.second;
        if (a.first.first != b.first.first) return a.first.first < b.first.first;
        return a.first.second < b.first.second;
    });
    std::string out; char b[512];
    std::snprintf(b, sizeof(b), "# samples=%u interval_ms=%u threads_total=%llu main_base=0x%llx main_size=0x%llx main_module=%s\n", samples, interval_ms, (unsigned long long)total, (unsigned long long)mb, (unsigned long long)msz, main_name.c_str());
    out += b;
    for (size_t i = 0; i < rows.size() && i < 40; ++i) {
        std::snprintf(b, sizeof(b), "%llu module=%s rva=0x%llx\n", (unsigned long long)rows[i].second, rows[i].first.first.c_str(), (unsigned long long)rows[i].first.second);
        out += b;
    }
    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"rip_histogram.txt"), out);
}
}  // namespace vxb
