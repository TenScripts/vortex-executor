# Testing

## What runs here and in GitHub Actions

The Linux workspace cannot run Windows binaries: there is no Wine, no Windows
desktop and no GPU. The engine code (`src/engine/vx_engine.cpp`) is
platform-independent and is tested natively on Linux with
`build-linux/bin/vx_engine_test`.

The `windows-latest` workflow job `.github/workflows/build.yml` does:

1. **Build** - CMake + Visual Studio 2022 x64, Release. Builds `VxDll.dll`,
   `VxGui.exe`, `VxInjector.exe`, `VxRun.exe`, `VxTestTarget.exe` and
   `vx_engine_test.exe`.
2. **Engine host test** - `vx_engine_test.exe` links the same engine source as
   the DLL. It covers `print`, `warn`, `loadstring`, `getgenv`,
   `identifyexecutor`, `game` / `Players`, `Instance.new`, runtime errors,
   syntax errors, non-string errors, 60 alternating runs, runaway-loop timeout,
   recovery, and removed unsafe globals.
3. **Real injection and DLL worker test** - `tests/ipc_test.ps1` starts
   `VxTestTarget.exe`. That program calls `SetProcessMitigationPolicy` with
   `ProcessBinarySignaturePolicy` enabled, the same mitigation that blocks
   `LoadLibrary` of an unsigned DLL in Vortex. `VxInjector.exe` then manual-maps
   the real `VxDll.dll` and waits for its heartbeat. `VxRun.exe` sends scripts
   through the real file IPC to the DLL worker. The script checks:
   - `print("hello")`
   - `warn`, `loadstring`, `getgenv`, `identifyexecutor`
   - `game:GetService("Players")`, `Players:GetPlayers()`, `LocalPlayer`
   - `Instance.new("Part")`, parenting, `FindFirstChild`, `GetChildren`,
     `GetDescendants`, `Clone`, `Destroy`, `GetFullName`, `IsA`, `tostring`
   - runtime, syntax, bad-`loadstring` and non-string errors
   - 16 alternating good and bad runs, then a final good run
   - an infinite loop stopped by the 15 second timeout, then recovery
   - a second injector call (must report `ALREADY_ATTACHED`)
   - the target process is still alive at every stability check
4. **Real Vortex end-to-end test** - `tests/vortex_test.ps1`, conditional. See
   below.
5. **Package and publish** - zip and SHA-256 sums, upload the Actions artifact,
   and create a prerelease `build-<run number>` containing the zip.

## Why the real Vortex step is skipped by default

`Vortex.exe` is a release asset in the separate private repository
`TenScripts/vortex-win`. The `GITHUB_TOKEN` that GitHub Actions gives to a
workflow can read only the repository that runs the workflow
(`TenScripts/vortex-executor`). GitHub does not allow that token to download
assets from another private repository. The workflow therefore prints this
reason and skips the step unless a repository secret named
`VORTEX_WIN_TOKEN` is present.

To enable the real Vortex test:

1. Create a fine-grained personal access token that can read
   `TenScripts/vortex-win` (Contents: Read-only is enough).
2. In `TenScripts/vortex-executor`, open Settings -> Secrets and variables ->
   Actions -> New repository secret.
3. Name it `VORTEX_WIN_TOKEN` and save the token there.
4. Run the workflow again (push to `main` or Actions -> Run workflow).

When the secret is present, the workflow downloads release asset
`Vortex.exe` (asset id `954769872`), checks its SHA-256, starts Vortex, waits
for its main window and menu, injects `VxDll.dll` with `VxInjector.exe`, and
runs `print("hello")`, the basics script, error recovery and six more runs.

The runner has a desktop session but no hardware GPU; Windows provides the
WARP software adapter. If Bevy/wgpu in Vortex refuses to start on the runner,
`tests/vortex_test.ps1` prints the newest `%LOCALAPPDATA%\Vortex\logs\*` and
`crash.log` tail and fails with the exit code. That output is the exact
runner-side reason. The host and manual-map tests above still cover all executor
code independently of Vortex's renderer.

## Local Linux check

```bash
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release -DVX_LUAU_DIR=/path/to/luau-0.665
cmake --build build-linux --target vx_engine_test -j2
./build-linux/bin/vx_engine_test
```

Result on 2026-12-27: all engine tests passed.

## Cleanup

`tests/ipc_test.ps1` and `tests/vortex_test.ps1` stop their target processes in
a `finally` block and remove `%TEMP%\vortex_exec\<pid>`. The workflow never runs
Vortex on any PC other than its own temporary Windows runner.
