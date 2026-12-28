# Real game access for the Vortex executor

This document describes how scripts reach Vortex 0.12.0's live game tree, how
to run the diagnostic, and what to send back if it fails.

## Goal

Scripts must reach Vortex's live game tree, like a Roblox executor:

```lua
print(game.Players.LocalPlayer.Character.Humanoid.WalkSpeed)
game.Players.LocalPlayer.Character.Humanoid.WalkSpeed = 50
```

Plus `Workspace`, `GetChildren`, `FindFirstChild`, `Parent`, `Name`,
`ClassName`, `GetService`, and properties.

## How it works

- `VxDll.dll` is manual mapped into `Vortex.exe`. It owns its own Luau state.
- On attach, the worker thread tries to find Vortex's live game objects by a
  runtime scan over the loaded `Vortex.exe` module. It does not use a hardcoded
  RVA. Every candidate pointer is validated before use (readable memory, sane
  fields). A bad pointer never crashes Vortex.
- If the scan finds a usable tree, `game` becomes a proxy over Vortex's real
  objects: `Name`, `ClassName`, `Parent`, `GetChildren`, `GetDescendants`,
  `FindFirstChild`, `FindFirstChildOfClass`, `WaitForChild`, `IsA`,
  `GetService`, and child-by-name index read from Vortex memory.
- If the scan does not find a usable tree, the executor keeps the in-memory
  fake tree as a fallback. Scripts still run; they just do not touch Vortex's
  real world. This is the same behaviour as before this work.
- All access goes through safe memory probes (`__try`/`__except`). A failed
  probe leaves the fallback in place and is recorded in the diagnostic log.

## How to run the diagnostic

From a terminal in the folder with the built files:

```powershell
.\VxRun.exe --pid <PID> --diag
```

Or attach first and then run:

```powershell
.\VxInjector.exe --process Vortex.exe --dll .\VxDll.dll
.\VxRun.exe --diag
```

`--diag` writes a clear log file and prints its path. The log contains:

- Vortex module base and SizeOfImage
- lua_State / game pointer candidates with confidence
- Players service pointer, LocalPlayer pointer, Character pointer, Humanoid
  pointer
- WalkSpeed value (read) and the result of a write test (if enabled)
- Reason and confidence for every step

The log file is cleared at the start of each run, so a single run is enough.
Send the whole log file back; do not edit it.

## Script to try

```lua
local P = game:GetService("Players")
print("Players", P.Name, P.ClassName)
local lp = P.LocalPlayer
print("LocalPlayer", lp and lp.Name, lp and lp.UserId)
local ch = lp and lp.Character
print("Character", ch and ch.Name)
local hum = ch and ch:FindFirstChild("Humanoid")
print("Humanoid", hum and hum.ClassName)
print("WalkSpeed before", hum and hum.WalkSpeed)
if hum then hum.WalkSpeed = 50 end
print("WalkSpeed after", hum and hum.WalkSpeed)
print("Workspace children", #game.Workspace:GetChildren())
```

## What to send back if it fails

1. The full `--diag` log file.
2. The output of the script above (exit code and text).
3. Vortex version and build (from `%LOCALAPPDATA%\Vortex\logs\vortex.log*`
   first line).
4. Whether Vortex was at the main menu or in a game world when you ran it.
5. No sign-in, password, or token ever. Do not include them in logs or
   commit messages.

## Script to run on Hamza's PC

The Windows runner cannot load a game world (no sign-in), so it cannot produce
the live game-tree evidence. Run this on Hamza's PC instead:

1. Build (or download the latest prerelease) and stage `VxDll.dll`,
   `VxInjector.exe`, `VxRun.exe`.
2. Start Vortex 0.12.0 normally and join any game world (so Players and
   Workspace are populated).
3. In a terminal:

   ```powershell
   .\VxInjector.exe --process Vortex.exe --dll .\VxDll.dll
   .\VxRun.exe --diag
   ```
4. Copy the printed diag.txt path. Send back the whole file. Do not edit it.
   Do not include any sign-in, password, or token.

The diag must show non-zero `game_ptr`, `players_ptr`, `local_player_ptr`,
`character_ptr`, `humanoid_ptr`, and a `walkspeed=` value. With that evidence
the instance offsets can be filled in and the real proxy enabled.

## Limits

- Windows x64 only.
- Vortex 0.11.3 is not tested with this build.
- Roblox task scheduling (`task.wait`, `task.spawn`, Heartbeat) and real game
  events are not implemented.
- If the real tree is not found, the fallback fake tree is used and the
  script behaves as before.