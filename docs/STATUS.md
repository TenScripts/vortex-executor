# Real game bridge - status

Updated: 2026-12-28 (turn 9 - scanner build shipped)

## Goal

Make scripts run by `VxDll.dll` use Vortex 0.12.0's live game objects, like a
Roblox executor. The first proof is:

```lua
print(game.Players.LocalPlayer.Character.Humanoid.WalkSpeed)
game.Players.LocalPlayer.Character.Humanoid.WalkSpeed = 50
```

Plus `Workspace`, `GetChildren`, `FindFirstChild`, `Parent`, `Name`, `ClassName`,
`GetService`, and properties.

## What works now

Commit `aab5913` builds and pushes a real in-process scanner in `vxb::scan()`.
The scanner runs inside Vortex on a real game, time-boxed to 20 s, and reports
Lua_State candidates (with self-reference check) and instance-name pointer hits.
It keeps the fake tree as fallback when nothing passes.

- `VxGui.exe`, `VxDll.dll`, `VxInjector.exe`, `VxRun.exe` build on
  `windows-latest`.
- `vx_engine_test` and `vx_bridge_chain_test` both pass.
- Manual mapping into a process with the binary-signature mitigation works.
- Embedded Luau 0.665 engine: `print`, `warn`, `loadstring`, `getgenv`,
  `identifyexecutor`, errors, timeouts, repeated runs.
- Safe memory probes (`src/common/vx_probe.h`) and a real-game bridge scanner
  (`src/dll/vx_bridge.*`) are in place. The bridge runs at startup and on
  `VxRun.exe --diag`, writing `diag.txt`.
- `VxDiag.cmd` (self-elevating) + `VxDiag.ps1` (worker) are the single
  double-click entry point for Hamza.
- CI auto-publishes a prerelease on push to main. `build-139` (run 139, commit
  `8a68c792`) is the current green prerelease: it builds the real in-process
  scanner (`vxb::scan()`), includes `VxDiag.cmd`/`VxDiag.ps1` and
  `test_tree.luau` in the zip, and passed all engine + IPC tests.
  (Earlier main was broken: mangled vx_bridge.cpp, junk test files, and a
  workflow that failed to parse due to `secrets` in an `if:`; all fixed.)
- `tools/runner/test_tree.luau` is now packaged into the release zip.

## What is left

1. Run the new scanner on Hamza's PC (real game world) and send back diag.txt.
   The scanner reports Lua_State candidates and instance-name hits with
   confidence and hex evidence. No offsets are hardcoded; everything comes from
   the live process.
2. With the diag evidence, fill in the instance offsets and enable the real
   proxy. Keep the fake tree as fallback.
3. Run a real Vortex test on the Windows runner using the game-runner workflow.
4. Keep all existing tests green.

## Addresses found so far (0.12.0)

Image base `0x140000000`, SizeOfImage `0x86e2000`. All RVAs from image base.

- `lua_newstate` `0x5322f90` (prologue verified).
- `lua_resume` `0x5326330` (prologue verified).
- String `instance access requires an active engine entry` at RVA `0x7a128c0`,
  referenced at `0x2321634`.
- String `missing thread metadata` at RVA `0x5b5d988`.
- Instance-name string cluster at RVA `0x59c2000..0x59c2600` (Players,
  Workspace, Humanoid, Character, WalkSpeed, LocalPlayer, DataModel).
- `lua_State::status` at `+0x03`, `ci` at `+0x20`, `base_ci` at `+0x40`,
  `nCcalls` at `+0x50`. `global_State` size `0x6f8`.
- Vortex is Rust/Bevy; instance classes live under `vortex_engine::instances`.

Confidence: high for Luau VM RVAs. Medium for the instance string cluster.
Low for any instance pointer or field offset (not found yet).

## Exact next step

Hamza double-clicks `VxDiag.cmd` (one UAC prompt) while Vortex is in a game
world, waits for "DONE diag.txt is in this folder", and sends back `diag.txt`.
Then runs `VxRun.exe --pid <PID> --file test_tree.luau` and sends the output.
Until the diag evidence arrives, the fake tree remains the default.

## What a new session should do first

1. Read `docs/REAL_GAME.md` and `docs/OFFSETS_0.12.0.md`.
2. Check the latest game-runner artifact for diag.txt evidence.
3. Build the Linux engine tests to confirm baseline green.
