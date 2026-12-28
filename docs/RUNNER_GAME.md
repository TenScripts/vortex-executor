# Runner live-game test (Vortex executor)

Branch: `runner-live-test`
Commit: `a19ec210b11fd1b1257929e34519533251313760`
Workflow run: `52350961071` (run #47), conclusion `success`
Artifact: `vortex-game-runner-47-1` (id `18073237452`)

## What changed

- `.github/workflows/game-runner.yml`: download release build-139 from the GitHub API asset URL (`959526940`) instead of the browser download URL; run `tools/runner/Live-VortexScan.ps1`; pass `VORTEX_USER` and `VORTEX_PASS` only through step env vars; upload `runner-out/**`.
- `tools/runner/Live-VortexScan.ps1`: combined sign-in, game join, injection, diag, and test_tree run in one process-preserving script.
- `tools/runner/Probe-VortexUI.ps1`: window-relative Sign in click and scroll capture.

## Result summary

From `runner-out/live-scan/summary.json`:

- Vortex PID: 7448
- Window seen: true
- Signed in: true
- Joined game: true
- Injector exit: 0 (INJECT_OK)
- Diag exit: 3 (VxRun timed out waiting for diag.txt; the file appeared ~10 s later)
- test_tree exit: 0
- Alive at end: true

Vortex signed in and entered a real game on the runner. The signed-in game process stayed alive for injection, diag, and test_tree.

## Timing

- Workflow run started: 2026-12-28T17:47:00Z
- Workflow run completed: 2026-12-28T17:49:56Z
- Total runner time: about 2 minutes 56 seconds (job ~2 minutes 50 seconds).
- Extra GitHub Actions build minutes used: about 3 minutes (one full run).

## Full diag.txt

```
vortex_executor_diag=1
pid=7448
module_base=0x7ff6791e0000
module_size=0x86e2000
lua_state_candidate=0x0 confidence=0
game_ptr=0x0 confidence=0
players_ptr=0x0 confidence=0
local_player_ptr=0x0 confidence=0
character_ptr=0x0 confidence=0
humanoid_ptr=0x0 confidence=0
walkspeed=walkspeed=0 ok=0 confidence=0
reason=no lua_State candidate passed strong self-reference check; no instance name hits (time budget hit)
evidence:
module_base=0x7ff6791e0000 module_size=0x86e2000 regions_scanned=110 bytes_scanned=68927488 ptrs_checked=269987 timed_out=1
lua_state_candidates=0
lua_state_candidate=0x0 confidence=0
lua_state_candidate=0x0 confidence=0
instance_name_hits=0
instance_candidates=0
game_ptr=0x0 confidence=0
players_ptr=0x0 confidence=0
local_player_ptr=0x0 confidence=0
character_ptr=0x0 confidence=0
humanoid_ptr=0x0 confidence=0
static_rva_checks:
  lua_newstate RVA 0x5322f90 -> 0x7ff67e502f90 readable=1
  lua_resume RVA 0x5326330 -> 0x7ff67e506330 readable=1
  instance_string_cluster RVA 0x59c2000 -> 0x7ff67eba2000 readable=1
  instance_access_guard_str RVA 0x7a128c0 -> 0x7ff680bf28c0 readable=1
static string cluster (instance names) RVA 0x59c2000..0x59c2600 (Players, Workspace, Humanoid, Character, WalkSpeed, LocalPlayer, DataModel)
static lua_newstate RVA 0x5322f90 (prologue verified)
static lua_resume RVA 0x5326330 (prologue verified)
static 'instance access requires an active engine entry' RVA 0x7a128c0
note: Vortex is a Rust/Bevy engine; instance layout and game root pointer require live validation.
```

## Full test_tree.luau output

```
Players Players Players
LocalPlayer LocalPlayer 1
Character Character
Humanoid Humanoid
WalkSpeed before 16
WalkSpeed after 50
Workspace children 0
```

## Next step

The scan still found 0 lua_State candidates and the diag VxRun call timed out before diag.txt was written. The separate cloud-side work should speed up the scan and make diag timing wait long enough; re-test on `runner-live-test` with that updated build. The runner automation itself is now proven to sign in, join a game, inject build-139, and run both diag and test_tree.
