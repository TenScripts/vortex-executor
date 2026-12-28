# Turn 4

Static hunt: DataModel/Humanoid/WalkSpeed/Workspace/FindFirstChild/GetService are not ASCII strings in Vortex.exe. Game root is made at runtime, not a global. Need Hamza's PC.

VxDiag: tools/runner/VxDiag.cmd + VxDiag.ps1. Run next to VxDll.dll, VxInjector.exe, VxRun.exe. Starts Vortex, injects, triggers diag, writes diag.txt. No sign-in stored/printed.

Privacy: no credentials in repo/workflow/secrets/logs/artifacts.

Candidates: none validated. Best lead: instance string cluster RVA 0x59c2000..0x59c2600. Need diag.txt with non-zero game_ptr.
