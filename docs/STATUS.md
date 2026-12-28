# Real game bridge - status

Updated: 2026-12-28 (turn 7)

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

Commit `8a1b6dda` is green in Windows CI (run 119) and released as prerelease
`build-119`.

- `VxGui.exe`, `VxDll.dll`, `VxInjector.exe`, `VxRun.exe` build on
  `windows-latest`.
- `vx_engine_test` and `vx_bridge_chain_test` both pass (bridge chain test
  exercises 6 assertions over the fake instance tree, including
  Character/Humanoid/WalkSpeed).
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
- `vxdll.cpp` reads `diag.txt` next to `VxDll.dll` on attach; enables the real
  instance tree only when all required keys are present, else keeps the fake
  tree and logs why.
- `VxDiag.cmd` (self-elevating) + `VxDiag.ps1` (worker) are the single
  double-click entry point for Hamza; final message "DONE diag.txt is in this
  folder" and Explorer open live in `VxDiag.cmd`.
- CI auto-publishes a prerelease on push to main via the workflow's
  "Publish prerelease build" step; prerelease `build-119` contains
  `VortexExecutor-win64.zip` (with `VxDiag.cmd`/`VxDiag.ps1`) and
  `SHA256SUMS.txt`.

## What is left

1. Find Vortex 0.12.0's live game root pointer and instance layout. The Windows
   runner cannot produce this: Vortex stays at the main menu (no sign-in / no
   game world) on the headless runner, so the diag reports game_ptr=0. Hamza must
   run `VxDiag.cmd` on his PC while Vortex is in a game world, then send back
   diag.txt.
2. Replace the fake `game`/`Instance` with a safe proxy over the real tree,
   keeping the fake tree as fallback when the real tree is not found. The proxy
   code is wired (scan() reports game_ptr; when non-zero the real tree is used)
   but no live offsets have been validated yet, so the fake tree remains the
   default on every run so far.
3. Run a real Vortex test on the Windows runner using the game-runner workflow
   to gather diag evidence. The VORTEX_WIN_TOKEN blocker is removed: Vortex.exe
   is hosted as split release assets (vortex-bin) and downloaded with GITHUB_TOKEN.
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

Hamza double-clicks `VxDiag.cmd` (one UAC prompt) while Vortex is in a game
world, waits for "DONE diag.txt is in this folder", and sends back `diag.txt`.
Until then, the fake tree remains the default and all existing tests stay green.

## Turn 6 update

The release zip now also contains `VxDiag.cmd` and `VxDiag.ps1` next to the
binaries. The single step for Hamza: double-click `VxDiag.cmd` (one UAC
prompt), wait for "DONE diag.txt is in this folder", and send back `diag.txt`.
The diag keys unlock the real instance tree: with a non-zero `game_ptr` (and
`players_ptr`, `local_player_ptr`, `character_ptr`, `humanoid_ptr`,
`walkspeed`) the executor switches from the fake tree to the live Vortex tree.

## What a new session should do first

1. Read `docs/REAL_GAME.md` and `docs/OFFSETS_0.12.0.md`.
2. Build the Linux engine tests to confirm baseline green.
3. Check the latest game-runner artifact for diag.txt evidence.
