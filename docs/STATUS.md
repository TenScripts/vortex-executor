# Real game bridge - status

Updated: 2026-12-28 (turn 1)

## Goal

Make scripts run by `VxDll.dll` use Vortex 0.12.0's live game objects, like a
Roblox executor. The first proof is:

```lua
print(game.Players.LocalPlayer.Character.Humanoid.WalkSpeed)
game.Players.LocalPlayer.Character.Humanoid.WalkSpeed = 50
```

The rest of the tree must follow: `Workspace`, `Players`, `GetChildren`,
`FindFirstChild`, `GetService`, `Parent`, `Name`, `ClassName` and properties.

## What works now

Commit `987d1f0aa5468ecf344eec4bd3be6dedbbd809c6` is green in Windows CI
(run 11) and released as prerelease `build-11`.

- `VxGui.exe`, `VxDll.dll`, `VxInjector.exe`, `VxRun.exe` build on
  `windows-latest`.
- Manual mapping into a process with the binary-signature mitigation works.
  The injected DLL registers its unwind tables and uses Luau's longjmp path.
- Embedded Luau 0.665 engine: `print`, `warn`, `loadstring`, `getgenv`,
  `identifyexecutor`, errors, timeouts, repeated runs.
- `game` and `Instance` currently use a local fake tree inside `VxDll.dll`.
  They do not touch Vortex's live game.

## What is left

1. Find Vortex 0.12.0's live Luau state, game/DataModel object, and instance
   layout. `docs/BRIDGE_RESEARCH.md` (owned by the research chat) was not on
   `main` yet at the start of this turn.
2. Replace the fake `game`/`Instance` with a safe proxy over the real tree,
   while keeping the fake tree as a fallback when the real tree is not found.
3. Add a diagnostic command (`VxRun.exe --diag`) that writes a complete log:
   module base, game pointer, Players list, local player, character, humanoid,
   WalkSpeed, plus confidence and reasons.
4. Add tests for the bridge mapping logic (a test host with a fake instance
   tree is acceptable). Keep all existing tests green.
5. Write `docs/REAL_GAME.md` with use, diagnostic and failure-report steps.

## Exact next step

Statically locate the Vortex 0.12.0 engine Luau state and game object from
`Vortex.exe` (strings around the 0.11.3 anchors, `lua_newstate` callers and the
"instance access requires an active engine entry" guard), record evidence, then
design a runtime scan from injected code rather than a fixed RVA.
