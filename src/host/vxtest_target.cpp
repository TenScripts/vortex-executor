// VxTestTarget.exe - harmless process used by CI to test the real injector.
// It enables the same binary-signature mitigation used by Vortex, so
// LoadLibrary of VxDll.dll would fail and only the manual mapper can work.

#define _WIN32_WINNT 0x0A00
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
    policy.MicrosoftSignedOnly = 1;
    BOOL enabled = SetProcessMitigationPolicy(ProcessSignaturePolicy, &policy, sizeof(policy));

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
