#include "vx_bridge.h"

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>

int main() {
    HMODULE mod = GetModuleHandleW(nullptr);
    uintptr_t base = reinterpret_cast<uintptr_t>(mod);
    uintptr_t target = base + 0x2321420;

    void* mem = VirtualAlloc(reinterpret_cast<void*>(target), 4096,
                             MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!mem || mem != reinterpret_cast<void*>(target)) {
        std::printf("FAIL: could not allocate stub at 0x%llx\n",
                    (unsigned long long)target);
        return 1;
    }

    unsigned char code[] = {
        0x48, 0x89, 0xC8,
        0x48, 0x01, 0xD0,
        0x4C, 0x01, 0xC0,
        0x4C, 0x01, 0xC8,
        0x90, 0x90,
        0xC3
    };
    std::memcpy(mem, code, sizeof(code));
    FlushInstructionCache(GetCurrentProcess(), mem, sizeof(code));

    using Fn = long long (__fastcall *)(void*, void*, void*, void*);
    Fn fn = reinterpret_cast<Fn>(target);

    int fails = 0;
    auto check = [&](bool c, const char* w) {
        if (c) std::printf("  PASS  %s\n", w);
        else { ++fails; std::printf("  FAIL  %s\n", w); }
    };

    bool inst = vxb::install_instance_hook(base);
    check(inst, "install_instance_hook");
    vxb::set_instance_hook_enabled(true);

    long long r1 = fn(reinterpret_cast<void*>(1), reinterpret_cast<void*>(2),
                      reinterpret_cast<void*>(3), reinterpret_cast<void*>(4));
    long long r2 = fn(reinterpret_cast<void*>(1), reinterpret_cast<void*>(2),
                      reinterpret_cast<void*>(3), reinterpret_cast<void*>(4));
    check(r1 == 10, "first call returns 10");
    check(r2 == 10, "second call returns 10");

    std::string dump = vxb::dump_hook();
    check(dump.find("total=2") != std::string::npos, "dump total=2");
    check(dump.find("rdx=0x2") != std::string::npos, "dump contains rdx=0x2");
    check(dump.find("r8=0x3") != std::string::npos, "dump contains r8=0x3");
    check(dump.find("r9=0x4") != std::string::npos, "dump contains r9=0x4");

    std::printf("--- dump_hook (excerpt) ---\n%s\n", dump.c_str());

    vxb::set_instance_hook_enabled(false);
    vxb::uninstall_instance_hook();
    long long r3 = fn(reinterpret_cast<void*>(1), reinterpret_cast<void*>(2),
                      reinterpret_cast<void*>(3), reinterpret_cast<void*>(4));
    check(r3 == 10, "call after uninstall returns 10");

    VirtualFree(mem, 0, MEM_RELEASE);

    std::printf(fails == 0 ? "ALL HOOK TESTS PASSED\n" : "HOOK TESTS FAILED: %d\n", fails);
    return fails == 0 ? 0 : 1;
}
