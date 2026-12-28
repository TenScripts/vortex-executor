// VxTestTarget.exe - harmless process used by CI to test the real injector.
// It enables the same binary-signature mitigation used by Vortex, so
// LoadLibrary of VxDll.dll would fail and only the manual mapper can work.

#include <windows.h>

#include <cstdio>
#include <cstdlib>

int wmain(int argc, wchar_t** argv) {
    unsigned seconds = 120;
    if (argc >= 2) {
        unsigned long v = wcstoul(argv[1], nullptr, 10);
        if (v > 0 && v <= 600) seconds = static_cast<unsigned>(v);
    }

    PROCESS_MITIGATION_BINARY_SIGNATURE_POLICY policy{};
    policy.Flags = PROCESS_MITIGATION_BINARY_SIGNATURE_POLICY_ENABLE;
    BOOL enabled = SetProcessMitigationPolicy(ProcessBinarySignaturePolicy, &policy, sizeof(policy));

    std::printf("VxTestTarget pid=%lu signature_policy=%s\n",
                static_cast<unsigned long>(GetCurrentProcessId()),
                enabled ? "enabled" : "failed");
    std::fflush(stdout);

    ULONGLONG start = GetTickCount64();
    while (GetTickCount64() - start < static_cast<ULONGLONG>(seconds) * 1000ull) {
        Sleep(100);
    }
    return 0;
}
