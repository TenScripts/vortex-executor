# Real game bridge - status

Updated: 2026-12-28 (turn 13 - dump_lua captured)

## Turn 13 changes (this task)

- `tools/runner/Test-VortexAttach.ps1`: added a `VxRun --dump-lua` invocation
  (label `dump-lua`) after the on-demand diag step, saving its stdout to
  `attach/dump_lua.txt` (also copied to `attach/ipc`).
- Pushed to `main` (commit 93b59add); game-runner runs #55 (push) and #56
  (dispatch) both completed success and uploaded artifacts containing
  `attach/dump_lua.txt`.
- `docs/STATUS.md`: turn-13 findings appended (see below).

## Turn 12 changes

- Adopted offsets from branch `luau-layout-research` (docs/LUAU_LAYOUT_0.12.0.md):
  string cluster RVA corrected to 0x59c3f18..0x59c46ce. Guard function at RVA
  0x2321420 (size 0x67c), xref at 0x2321634. lua_State/global_State offsets
  match the 0.12.0 layout (gt at +0x58, mainthread at +0x308, strt 0x20 bytes).
- `src/dll/vx_bridge.cpp`: added `dump_lua()` (VxRun --dump-lua). It scans, then
  reads the confirmed lua_State, dumps the globals table, scans global_State for
  registry table candidates, walks the string table reporting runtime-name hits,
  and reports the guard function bytes. Added `consume_dump_lua_trigger`.
- `src/dll/vxdll.cpp`: on-demand dump_lua trigger handling writes dump_lua.txt.
- `src/injector/vxrun.cpp`: added `--dump-lua`; diag wait raised to 150 s.
- `src/dll/vx_bridge.h`: declarations for dump_lua and consume_dump_lua_trigger.
- CI: keep green; publish new prerelease build.

## Goal

Make scripts run by `VxDll.dll` use Vortex 0.12.0's live game objects, like a
Roblox executor. The first proof is:

```lua
print(game.Players.LocalPlayer.Character.Humanoid.WalkSpeed)
game.Players.LocalPlayer.Character.Humanoid.WalkSpeed = 50
```

## Dump findings (run #55, module_base=0x7ff71c400000)

- lua_State = 0x1bd5eb6e750 (confidence 95, layout 1), g=0x1bd5eb6e7e0,
  gt=0x1bd5eb9e930, top=base=0x1bd5ea544c0.
- global_State: strt_hash=0x1bd580cd440, nuse=728, size=1024,
  mainthread@0x308 == L (selfref=1). Confirms mainthread offset 0x308.
- Registry table (g+0x620 = 0x1bd5eb9e900) and globals table (gt) resolve to
  the same table 0x1bd5eb9e930 (128 nodes). It holds `warn`, `gcinfo`,
  `tick`, `task` (+defer/cancel/wait/delay). There is NO `game`/`Players`/
  `Workspace`/`Humanoid` global in this Vortex Lua state: the instance tree is
  not exposed through Luau; the executor's fake tree is what scripts see.
- Lua string table (1024 buckets, 728 interned strings) contains 15 runtime
  instance/property names: RunService, PrimaryPart, UserInputService,
  LocalPlayer, Debris, Name, CurrentCamera, Health, Character, WalkSpeed,
  HipHeight, Parent, TweenService, JumpPower, MaxHealth. So the heap DOES
  carry runtime instance names, but only property/service names - no
  per-instance objects or a parent/child tree in Luau.
- tables_seen=2, tables_with_mt=0: no metatables on the dumped tables, so no
  "Name"/"ClassName"/"Children" shape is reachable from the registry.
- Guard function: RVA 0x2321420, size 0x67c, xref 0x2321634. Entry bytes
  `48 83 ec 58 48 8b 01 4c 8d 05 12 02 18 03 49 63 04 80 4c 01 c0 ff e0`
  = `sub rsp,0x58; mov rax,[rcx]; lea r8,[rip+0x3180212]; movsxd rax,[r8+rax*4]; add r8,rax; jmp r8`:
  a jump-table dispatch keyed by the type code at *[instance_ptr] (first arg in
  rcx). The error string `instance access requires an active engine entry`
  (guard_str=0x7ff723e128c0) is reached on the invalid branch
  (`lea rax,[rip+0x56f1285]; mov r8d,0x2f; jmp +0x444`). So instance
  property access enters at RVA 0x2321420 with the instance pointer in rcx.

## Conclusion

- The Lua heap has runtime instance/property names (15 hits) but no instance
  tree; the tree lives in the Rust/Bevy engine and is reached through the
  guard dispatch at RVA 0x2321420. The fake tree remains the fallback so
  scripts still run.
- Next work: hook the guard entry to capture instance pointers and their type
  codes, then map Lua reads/writes to engine accessors; build a proxy layer
  on top. Estimated: hook + pointer capture ~2-3 h, engine accessor mapping
  ~4-6 h, proxy + tests ~3-4 h (total ~9-13 h), assuming CI verification
  per change.

## CI state

- Build #153 (42936865) and #152 (be76c929) green; prereleases published.
- Game-runner runs #55/#56 (93b59add) completed success; artifacts uploaded.
