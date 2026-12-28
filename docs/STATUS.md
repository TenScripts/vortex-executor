# Real game bridge - status

Updated: 2026-12-28 (turn 2)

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
- Embedded Luau 0.665 engine: `print`, `warn`, `loadstring`, `getgenv`,
  `identifyexecutor`, errors, timeouts, repeated runs.
- `game` and `Instance` currently use a local fake tree inside `VxDll.dll`.
  They do not touch Vortex's live game.

## What is left

1. Find Vortex 0.12.0's live Luau state, game/DataModel object, and instance
   layout. Static strings and RVAs are recorded in `docs/OFFSETS_0.12.0.md`.
   A runtime scan in injected code is preferred over a fixed RVA.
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

## Addresses found so far (0.12.0)

Image base `0x140000000`, SizeOfImage `0x86e2000`. All RVAs from image base.

- `lua_newstate` `0x5322f90` (prologue `55 57 56 53 48 83 ec 28 ...`).
- `lua_resume` `0x5326330` (prologue `56 53 48 83 ec 38 0f b6 41 03 ...`).
- String `instance access requires an active engine entry` at RVA `0x7a128c0`,
  referenced at `0x2321634`.
- String `missing thread metadata` at RVA `0x5b5d988`.
- String `cannot resume dead coroutine` at RVA `0x7d506eb`.
- String `cannot resume non-suspended coroutine` at RVA `0x7d507a0`.
- `lua_State::status` at `+0x03`, `ci` at `+0x20`, `base_ci` at `+0x40`,
  `nCcalls` at `+0x50`. `global_State` size `0x6f8`.

Instance-name string cluster (candidate property table) at RVA `0x59c2000`-
`0x59c2600`, including `Players`, `Workspace`, `Humanoid`, `Character`,
`WalkSpeed`, `LocalPlayer`, `DataModel`. A dispatch table of function pointers
sits at `0x59c2000`. These are static addresses only; they must be validated
at runtime before use.

Confidence: high for Luau VM RVAs (verified prologues). Medium for the instance
string cluster (strings confirmed, owning module/code not yet confirmed). Low
for any instance pointer or field offset (not found yet).

## What a new session should do first

1. Read `docs/REAL_GAME.md` (once written) and `docs/OFFSETS_0.12.0.md`.
2. Build the Linux engine tests (`cmake ... && vx_engine_test`) to confirm the
   baseline is green.
3. Implement `VxRun.exe --diag` and the safe memory probe helpers first; those
   are the tools that make every later step testable on a PC.
