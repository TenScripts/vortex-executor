#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "vx_bridge.h"

int main() {
    // Three instance buffers with known first 4 bytes (type codes 0,1,2).
    uint64_t inst[3] = { 0, 1, 2 };

    // Allocate a 64-byte executable stub (allocation granularity gives >=64KB).
    void* stub = VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) { std::printf("stub_test total=0 types= ok=0\n"); return 1; }

    const unsigned char prologue[] = {
        0x48,0x83,0xec,0x58, 0x48,0x8b,0x01, 0x4c,0x8d,0x05,0x12,0x02,0x18,0x03,
        0x49,0x63,0x04,0x80, 0x4c,0x01,0xc0, 0xff,0xe0
    };
    std::memcpy(stub, prologue, sizeof(prologue));
    unsigned char* s = static_cast<unsigned char*>(stub) + 23;
    s[0]=0x48; s[1]=0x83; s[2]=0xc4; s[3]=0x58; s[4]=0xc3;
    for (int i = 28; i < 64; ++i) static_cast<unsigned char*>(stub)[i] = 0x90;

    // Build a jump table so the prologue's indirect jump lands on the safe code.
    // r8 = stub + 0x3180220 (as in the real guard). Allocate backing for it.
    const uintptr_t r8 = reinterpret_cast<uintptr_t>(stub) + 0x3180220;
    const uintptr_t base = r8 & ~static_cast<uintptr_t>(0xFFFF);
    void* jt = VirtualAlloc(reinterpret_cast<void*>(base), 256 * 1024,
                            MEM_COMMIT | MEM_RESERVE | MEM_FIXED, PAGE_READWRITE);
    bool table_ok = (jt != nullptr);
    if (table_ok) {
        const int32_t off = static_cast<int32_t>(reinterpret_cast<uintptr_t>(stub) + 23 - r8);
        for (int i = 0; i < 3; ++i) {
            *reinterpret_cast<int32_t*>(r8 + static_cast<uintptr_t>(i) * 4) = off;
        }
    }

    const unsigned char* q = static_cast<const unsigned char*>(stub);

    // Install the hook the same way vxdll.cpp does (target = module_base + 0x2321420).
    // Pass a synthetic module base so the computed target equals our stub.
    if (reinterpret_cast<uintptr_t>(stub) < 0x2321420) { std::printf("stub_test total=0 types= ok=0\n"); return 1; }
    const uintptr_t mod_base = reinterpret_cast<uintptr_t>(stub) - 0x2321420;
    const bool installed = vxb::install_instance_hook(mod_base);
    const bool patched_ok = installed && q[0] == 0x48 && q[1] == 0xb8;

    vxb::set_instance_hook_enabled(true);

    // Call the stub through its patched entry 3 times.
    typedef void (__fastcall *StubFn)(void*, void*, void*, void*);
    StubFn fn = reinterpret_cast<StubFn>(stub);
    for (int i = 0; i < 3; ++i) {
        fn(&inst[i], nullptr, nullptr, nullptr);
    }

    // Inspect the record ring.
    std::string dump = vxb::dump_hook();
    long total = 0;
    std::sscanf(dump.c_str(), "hook_installed=%*d enabled=%*d total=%ld", &total);

    bool ok = installed && patched_ok && table_ok && (total == 3);
    // Check each instance pointer and type code appears.
    char hex[64];
    for (int i = 0; i < 3; ++i) {
        std::snprintf(hex, sizeof(hex), "0x%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(&inst[i])));
        if (dump.find(hex) == std::string::npos) ok = false;
    }
    for (int i = 0; i < 3; ++i) {
        char needle[64];
        std::snprintf(needle, sizeof(needle), "type=%d count=1", i);
        if (dump.find(needle) == std::string::npos) ok = false;
    }

    std::printf("stub_test total=%ld types=0,1,2 ok=%d\n", total, ok ? 1 : 0);
    return ok ? 0 : 1;
}
