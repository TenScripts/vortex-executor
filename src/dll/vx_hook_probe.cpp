#include "vx_hook_probe.h"

#include <cstdio>
#include <cstring>

namespace {
std::string hex_dump_n(uintptr_t addr, size_t n) {
    unsigned char raw[64];
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), raw, n, &got) || got != n)
        return "(unreadable)";
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        char h[4];
        std::snprintf(h, sizeof(h), "%02x", raw[i]);
        s += h;
        if (i + 1 < n) s += " ";
    }
    return s;
}
}  // namespace

namespace vxb {

bool hook_self_test(std::string& out) {
    HMODULE mod = GetModuleHandleW(nullptr);
    if (!mod) {
        out += "hook_self_test: no module handle\n";
        return false;
    }
    uintptr_t target = reinterpret_cast<uintptr_t>(mod) + 0x2321420;

    typedef void (__fastcall *GuardFn)(void*, void*, void*, void*);
    GuardFn fn = reinterpret_cast<GuardFn>(target);

    // Test 1: instance = nullptr
    __try {
        fn(nullptr, nullptr, nullptr, nullptr);
        out += "self_test null_instance: completed without crash\n";
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        char b[128];
        std::snprintf(b, sizeof(b), "self_test null_instance: exception 0x%lx\n", GetExceptionCode());
        out += b;
    }

    // Test 2: instance = 0x10
    __try {
        fn(reinterpret_cast<void*>(0x10), nullptr, nullptr, nullptr);
        out += "self_test 0x10_instance: completed without crash\n";
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        char b[128];
        std::snprintf(b, sizeof(b), "self_test 0x10_instance: exception 0x%lx\n", GetExceptionCode());
        out += b;
    }

    // Test 3: instance = pointer to 64-byte buffer (first dword = 1)
    {
        unsigned char buf[64];
        std::memset(buf, 0, sizeof(buf));
        *reinterpret_cast<uint32_t*>(buf) = 1;
        __try {
            fn(buf, nullptr, nullptr, nullptr);
            out += "self_test buffer_instance: completed without crash\n";
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            char b[128];
            std::snprintf(b, sizeof(b), "self_test buffer_instance: exception 0x%lx\n", GetExceptionCode());
            out += b;
        }
    }
    return true;
}

std::string hook_patch_bytes() {
    HMODULE mod = GetModuleHandleW(nullptr);
    if (!mod) return "(no module)";
    return hex_dump_n(reinterpret_cast<uintptr_t>(mod) + 0x2321420, 24);
}

}  // namespace vxb
