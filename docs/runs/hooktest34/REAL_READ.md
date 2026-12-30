# Real part read: turning proven part read into real Lua objects

## Status

This document tracks the work to turn the proven real part read (round 6,
run 52657681389, run_number 121) into real objects the executor's Lua can use.

## Proven so far (round 6, run 52657681389 / run_number 121)

- Session restore: `restored=True`, `SESSION_RESTORED skipping sign-in clicks`,
  world reached, no sign-in clicks needed.
- Heap scan: 9706 hits (BasePart 8, Part 9484, MeshPart 206, SpawnLocation 5,
  Seat 3). `instance_offset_distribution=0x98:4946`.
- Class record RVAs (from image base): BasePart 0x7967c38, Part 0x795a308,
  property table 0x5aa8130, parent chain BasePart -> PVInstance 0x7748c68 ->
  Instance 0x79e2140.
- Name read from `[instance]+0x00` (ptr) + `+0x08` (length), class/property block
  at `instance+0x98`, class record 0xb8 bytes.
- Hex dump: "Head Core" at 0x120, double read stable (`stable_name=1`).
- `dump_parts.txt`: 200 parts dumped.
- Screenshot proof: `04-world-confirm.png` (553 KB).
- Patch counters: hook installed=1 enabled=1 (guard + prop).

## Remaining work

1. `--dump-parts` as permanent VxRun option (already a flag in vxrun.cpp; needs
   verification that it prints instance address, class name, Name from pointer+length,
   and parent when available, bounded to 200, stable).
2. Locate Player and Humanoid class records and live instances; find WalkSpeed offset.
   ScanResult struct already has `players_ptr`, `local_player_ptr`, `character_ptr`,
   `humanoid_ptr`, `walkspeed`, `walkspeed_ok` fields. Implementation needed.
3. Wire real objects into Lua: `game.Players.LocalPlayer`, `.Character`, `.Humanoid`,
   `.Humanoid.WalkSpeed` (read+write), `game.Workspace:FindFirstChild(name)` / `.Name`
   on a real part. Use existing instance proxy layer; fake tree as fallback.
   Self test: `bridge.real_read`.
4. Evidence: hook_meta, world_probe (extended with player/humanoid), screenshot with
   part-name list, `docs/runs/<build>/REAL_READ.md` with run ids.

## Run ids

- Round 6 (final, session restore proven): run 52657681389 (run_number 121)
- Build artifact: `VortexExecutor-win64-hooktest34` (run 52650355793)
- Session artifact: `vortex-session` (119 bytes, run 52651135725)

## WalkSpeed offset

Still unknown. ScanResult has `walkspeed`/`walkspeed_ok`/`walkspeed_confidence`
fields but the detection logic is not yet implemented. The offset must be found
by scanning a Humanoid instance for a plausible float (16.0) and proving it by
writing 50 and reading back 50 in a later run.

## Branch map (confirmed)

- `runner-live-test`: PowerShell + game-runner.yml
- `hook-test`: C++ + workflows
- `main`: build-hooktest.yml (builds artifact used by runner)
