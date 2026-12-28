# Real game bridge - status

Updated: 2026-12-28 (turn 3)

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

Commit `987d1f0` is green in Windows CI (run 11) and released as prerelease
`build-11`.

- `VxGui.exe`, `VxDll.dll`, `VxInjector.exe`, `VxRun.exe` build on
  `windows-latest`.
- Manual mapping into a process with the binary-signature mitigation works.
- Embedded Luau 0.665 engine: `print`, `warn`, `loadstring`, `getgenv`,
  `identifyexecutor`, errors, timeouts, repeated runs.
- `game` and `Instance` use a local fake tree inside `VxDll.dll`. They do not
  touch Vortex's live game yet.
- Safe memory probes (`src/common/vx_probe.h`) and a real-game bridge scanner
  (`src/dll/vx_bridge.*`) are in place. The bridge runs at startup and on
  `VxRun.exe --diag`, writing `diag.txt` with module base, lua_State candidate,
  confidence, and static RVA verification. Bad pointers never crash Vortex.
- VxRun `--diag` mode triggers an on-demand scan and prints the log.

## What is left

1. Find Vortex 0.12.0's live game root pointer and instance layout. Static
   evidence: image base 0x140000000, SizeOfImage 0x86e2000; instance-name
   string cluster at RVA 0x59c2000..0x59c2600; Vortex is a Rust/Bevy engine
   with a Luau scripting layer ("vortex_engine::instances"). Offsets must be
   validated live.
2. Replace the fake `game`/`Instance` with a safe proxy over the real tree,
   keeping the fake tree as fallback when the real tree is not found.
3. Run a real Vortex test on the Windows runner using the game-runner workflow
   to gather diag evidence (needs VORTEX_WIN_TOKEN secret).
4. Add tests for the bridge mapping logic with a fake instance tree host.
5. Keep all existing tests green.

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

Run the game-runner workflow on `main` (with VORTEX_WIN_TOKEN if available) to
obtain a diag.txt from a live Vortex process, then refine the scanner using that
evidence. In parallel, keep the fake tree and all tests green.

## What a new session should do first

1. Read `docs/REAL_GAME.md` and `docs/OFFSETS_0.12.0.md`.
2. Build the Linux engine tests to confirm baseline green.
3. Check the latest game-runner artifact for diag.txt evidence.
