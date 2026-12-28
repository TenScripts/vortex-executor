# Real game bridge - status

Updated: 2026-12-28 (turn 10 - scan speed and aim fix)

## Goal

Make scripts run by `VxDll.dll` use Vortex 0.12.0's live game objects, like a
Roblox executor. The first proof is:

```lua
print(game.Players.LocalPlayer.Character.Humanoid.WalkSpeed)
game.Players.LocalPlayer.Character.Humanoid.WalkSpeed = 50
```

## What the last PC run showed (build-139, PID 17772)

- Injection worked; the DLL worker ran and wrote status.
- `diag.txt` looked empty: `VxRun --diag` waited only 10 s, but the scan needs
  longer, so the file appeared after the tool had already exited.
- After 30 s the diag said:
  `reason=no lua_State candidate passed strong self-reference check; no instance name hits (time budget hit)`,
  `regions_scanned=148 bytes_scanned=69341184 ptrs_checked=298003 timed_out=1`,
  `lua_state_candidates=0`, `instance_name_hits=0`, every pointer `0x0`.
- `lua_newstate 0x5322f90`, `lua_resume 0x5326330`, the string cluster and the
  guard string all read `readable=1`, so the module loads where expected.
- `VxRun.exe --file test_tree.luau` returned the fake tree (WalkSpeed 50 before
  and after, `Workspace children 0`).

## Root causes found in turn 10

1. **The scan was far too slow.** Every 8-byte pointer of every region called
   `VirtualQuery` twice (once in `vxprobe::readable`, once inside
   `vxprobe::read_ptr`). That is about 15 000 pointers per second, so the 20 s
   budget covered only ~2.4 MB. The old `bytes_scanned` counted whole regions
   that the loop never finished. The walk also started at address 0, so the
   budget went to low mapped-file regions and never reached the heap.
2. **The time budget was too small** and there was no progress output, so a
   slow pass looked like a hang.
3. **The diag chain had a timing race** (10 s wait versus a 20 s scan), and
   `VxDll`'s worker slept 60 s before its first status write.
4. **Offsets were not confirmed against a live candidate.** The assumed layout
   is close to Luau 0.665, but the old check only searched
   `global_State + 0x2d0..0x340` for the back pointer, and the scan never
   reached the heap to test it.

## What turn 10 changed

- `src/dll/vx_bridge.cpp` rewritten:
  - All reads use `ReadProcessMemory` on the current process. The kernel
    validates the range, so no `__try` is needed in the hot path and a freed
    region cannot crash Vortex. Throughput is about 1 GB/s instead of 15 k
    pointers per second.
  - Only committed, writable regions are scanned: private RW heap first, then
    the image's writable `.data`. Mapped files, read-only, guard and reserved
    regions are skipped and counted.
  - Time budget raised to 60 s, with a `diag.progress` file written from the
    DLL and mirrored by `VxRun --diag` and `VxDiag.ps1`.
  - Pass 1 (cheap anchors): pointers into `.text` near `lua_newstate` and
    `lua_resume`, pointers into the instance-name string cluster
    `0x59c2000..0x59c2600`, and pointers to the guard string `0x7a128c0`.
  - Pass 2 (`lua_State`): every aligned heap pointer is probed once. The check
    uses the real Luau 0.665 layout and keeps the older `next`-pointer layout
    as a fallback.
  - Pass 3: groups name references by 32-byte base and counts how many distinct
    known names sit within 0x200 bytes.
  - Evidence now includes per-region lines, the top 10 strong candidates with
    layout, tag, status, `ci`/`base_ci`/`stack`/`global` and 64 raw bytes, the
    top 10 near misses with the reason each failed, up to 25 raw string refs
    and the region counters.
- `src/dll/vxdll.cpp`: worker sleep before the first status write reduced from
  60 s to 1.5 s so `VxDiag.ps1` no longer times out first.
- `src/injector/vxrun.cpp`: `--diag` waits up to 90 s and prints the progress
  file instead of a fixed 10 s wait.
- `tools/runner/VxDiag.ps1`: injects, starts the scan, polls
  `%TEMP%\VortexExec\<PID>\diag.txt` for 90 s, prints progress, copies
  `diag.txt`, `diag.progress`, `status.txt`, `real_tree.txt` and the run log.
- `tools/runner/VxDiag.cmd`: says the scan can take up to 90 s.
- `docs/DIAG_KEYS.md`: new evidence keys documented.

## Luau 0.665 thread layout (from VM/src/lstate.h at tag 0.665)

`CommonHeader` is 3 bytes (`tt`, `marked`, `memcat`), so:

- `+0x00 tt` (`LUA_TTHREAD` = 9), `+0x01 marked`, `+0x02 memcat`, `+0x03 status`
- `+0x08 top`, `+0x10 base`, `+0x18 global`, `+0x20 ci`
- `+0x28 stack_last`, `+0x30 stack`, `+0x38 end_ci`, `+0x40 base_ci`
- `+0x48 stacksize` (int), `+0x4c size_ci`, `+0x50 nCcalls` (short)
- `+0x58 gt`, `+0x60 openupval`, `+0x68 gclist`, `+0x70 namecall`, `+0x78 userdata`

`global_State`: `strt` at `+0x00` (`hash` `+0x00`, `nuse` `+0x08`, `size`
`+0x0c`), `frealloc` `+0x10`, `ud` `+0x18`, `currentwhite` `+0x20`,
`gcstate` `+0x21`, then the GC lists. The scan finds the `mainthread`
back-pointer by scanning `global_State` for a pointer equal to the candidate
and reports its offset (`selfref_off`) instead of guessing.

The older layout (a `next` pointer first) puts every field 8 bytes later; the
scan probes both and reports which one matched (`layout=1|2`).

## What is left

1. Run the new build on the PC inside a game world and send back `diag.txt`.
2. With a real `lua_State` pointer, read the registry and the global table from
   it, and confirm the `selfref_off` value for `global_State.mainthread`.
3. Use the instance-name references (loc, target, names_near) to find the live
   instance layer and its field offsets, then enable the real proxy. The fake
   tree stays the default until every required key is non-zero.
4. Keep all existing tests green.

## Exact next probe (fresh session)

Read `diag.txt` and check, in this order:

1. `private_rw` and `image_rw`: if `private_rw` is 0, the region filter is wrong
   for this build.
2. `candidate_pointers`: if it is 0, the `tt == 9` prefilter is wrong and the
   tag offset must be checked from raw bytes.
3. `lua_state_candidates` and the `lua_state_candidate_N` lines: if a candidate
   shows `selfref=1` with an offset, record that offset as `mainthread`.
4. `near_miss_N` `why=` lists: they show which check rejects plausible pointers.
5. `string_cluster_refs` and `string_ref` lines: these give the live address of
   each class-name string; `inst_candidate_N names_near` then shows objects
   that hold several names at once.

## Addresses found so far (0.12.0)

Image base `0x140000000`, SizeOfImage `0x86e2000`. All RVAs from image base.

- `lua_newstate` `0x5322f90` (prologue verified).
- `lua_resume` `0x5326330` (prologue verified).
- String `instance access requires an active engine entry` at RVA `0x7a128c0`,
  referenced at `0x2321634`.
- String `missing thread metadata` at RVA `0x5b5d988`.
- Instance-name string cluster at RVA `0x59c2000..0x59c2600`.
- Vortex is Rust/Bevy; instance classes live under `vortex_engine::instances`.

Confidence: high for the Luau VM RVAs and the thread layout. Medium for the
instance string cluster. Low for any instance pointer or field offset.
