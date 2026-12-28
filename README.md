# Vortex Executor

A Windows x64 executor for the Vortex 0.12.0 client. It injects `VxDll.dll` into
`Vortex.exe` by manual mapping and runs Luau scripts in a separate executor state.

The repository is private. The built files are attached to the prerelease
`build-<run number>` of each green workflow run, and to the Actions artifact of
that run.

## Files

| File | Purpose |
|---|---|
| `VxGui.exe` | Win32 GUI: Attach, Status, Luau script box, Execute, Console. |
| `VxDll.dll` | Manual-mapped DLL. Owns the Luau state, executor globals and `game` / `Instance` objects. |
| `VxInjector.exe` | Command line injector (same manual mapper as `VxGui.exe`). |
| `VxRun.exe` | Command line client that sends one script to an attached process. |
| `VxTestTarget.exe` | CI-only process with the same binary-signature mitigation as Vortex. |

Keep `VxGui.exe` and `VxDll.dll` in the same folder.

## Use on a PC

1. Download `VortexExecutor-win64.zip` from the latest `build-*` prerelease and
   extract it. Keep all four files together.
2. Start `Vortex.exe` and wait until the main menu is visible.
3. Start `VxGui.exe`. If Vortex runs elevated, start `VxGui.exe` as administrator
   too. If Vortex is not elevated, a normal start is enough.
4. Click **Attach**. The status line shows the Vortex PID, DLL version and run
   count when the worker is ready. The DLL is mapped into Vortex; no
   `LoadLibrary` call is used, so the binary-signature mitigation does not block
   it.
5. Click **Status** at any time to check the heartbeat.
6. Put Luau code in the script box and click **Execute**. `print`, `warn` and
   errors go to the Console box. Errors do not close Vortex. A script that runs
   longer than 15 seconds is stopped with a timeout error.
7. To inject from a terminal instead:

   ```powershell
   .\VxInjector.exe --process Vortex.exe --dll .\VxDll.dll
   .\VxRun.exe --pid 1234 --script 'print("hello")'
   .\VxRun.exe --pid 1234 --file myscript.luau
   ```

   `VxInjector.exe` prints `INJECT_OK ...` after the DLL worker sends its first
   heartbeat. `VxRun.exe` exits 0 for a script that finished normally, 2 for a
   Luau error, 3 for no result, and 4 when no worker is attached.

## What works

- `print(...)` writes to the console.
- `warn(...)` writes `[WARN] ...` to the console.
- `loadstring(source [, chunkname])` compiles Luau source and returns a function,
  or `nil, error`.
- `getgenv()` returns the writable executor globals table. Values persist between
  Execute clicks.
- `identifyexecutor()` returns `"Vortex", "0.12.0"`.
- `game` is a DataModel object. `game:GetService("Players")` returns one cached
  `Players` service with `GetPlayers()`, `LocalPlayer` (a mock player named
  `LocalPlayer`, `UserId = 1`), `GetPlayerByUserId()`. `game.Workspace` and other
  `GetService(name)` calls return cached service instances.
- `Instance.new(className [, parent])` creates a Part, Folder, Player, Script or
  any other class name. Instances support `Name`, `ClassName`, `Parent`,
  `FindFirstChild`, `WaitForChild`, `GetChildren`, `GetDescendants`, `IsA`,
  `Destroy`, `Clone`, `GetFullName`, `SetParent`, `ClearAllChildren`, custom
  properties and `tostring`.
- Runtime errors, syntax errors, bad `loadstring` calls, non-string error
  objects, repeated runs and runaway loops are contained. The worker stays alive
  and the next run works.

## Limits

- **`game` and `Instance` are the executor's own compatible objects, not the
  live Vortex world tree.** `Players`, `Workspace` and instances created by
  `Instance.new` work as an in-memory Roblox-like tree. They do not read or
  change Vortex's real game state. The previous attempt's blocker ("instance
  access requires an active engine entry") comes from Vortex's engine binding;
  this build does not call that binding.
- This build runs the script in its own embedded Luau 0.665 state. It does not
  hook Vortex's `lua_resume`, so it does not inherit the read-only global table
  or game-thread resume problems. Re-derived Vortex offsets are recorded in
  [`docs/OFFSETS_0.12.0.md`](docs/OFFSETS_0.12.0.md) but are not required at run
  time.
- Roblox task scheduling (`task.wait`, `task.spawn`, `game:GetService("RunService").Heartbeat`)
  and real game events are not implemented. `WaitForChild` returns at once.
- Windows x64 only. Vortex 0.11.3 is not tested with this build.

## Build

Needs CMake 3.20 or newer and a C++17 compiler. On Windows, use Visual Studio
2022 with the x64 toolchain. CMake clones Luau tag `0.665` automatically unless
`-DVX_LUAU_DIR=<checkout>` is given.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
```

Outputs are in `build\bin`:

- `VxDll.dll`, `VxGui.exe`, `VxInjector.exe`, `VxRun.exe`, `VxTestTarget.exe`
- `vx_engine_test.exe` (same engine code, host test)

The engine also builds and tests on Linux:

```bash
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux --target vx_engine_test -j2
./build-linux/bin/vx_engine_test
```

## Test

The GitHub Actions workflow `.github/workflows/build.yml` runs on
`windows-latest`:

1. Builds all Windows binaries.
2. Runs `vx_engine_test.exe`.
3. Starts `VxTestTarget.exe` (binary-signature mitigation enabled), injects
   `VxDll.dll` with `VxInjector.exe`, and runs the full script test set through
   `VxRun.exe` and the DLL worker. This covers manual mapping, IPC, basics,
   errors, repeated runs, timeout recovery and double injection.
4. Runs the real Vortex client test only when the repository secret
   `VORTEX_WIN_TOKEN` can read the private `TenScripts/vortex-win` repository.
   Without that secret the step prints the exact reason it is skipped: the
   workflow's default `GITHUB_TOKEN` can read only `TenScripts/vortex-executor`.

See [`docs/TESTING.md`](docs/TESTING.md) for details and for the steps to enable
the real Vortex job.

## How it works

- `VxInjector.exe` / `VxGui.exe` open `Vortex.exe`, allocate `SizeOfImage`,
  apply DIR64 relocations, resolve imports against modules loaded in Vortex,
  write the image, and start the entry point with `CreateRemoteThread`. This does
  not call `LoadLibrary` in Vortex.
- `VxDll.dll` uses the static CRT. `DllMain` starts one worker thread per
  process. The worker creates its own Luau state, installs the executor
  environment, and polls `%TEMP%\vortex_exec\<pid>\`.
- The GUI writes `req.txt` and then `req.seq`. The worker writes `out.txt`
  atomically. `status.txt` carries a heartbeat every 400 ms.
- Each request is compiled with Luau 0.665 and run with `lua_pcall` on the
  worker thread. A safepoint interrupt stops runaway loops. The engine resets
  the stack after every run.

No test or build starts Vortex on this machine. No process is left running.
