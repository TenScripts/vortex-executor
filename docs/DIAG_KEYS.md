# diag.txt keys (offset bootstrap)

`VxRun --diag` / the `VxDll` worker write these keys (one per line, `key=value`).
The bootstrap loader reads them and fills the offset table at run time.
Unknown or zero values are ignored; the fake tree stays the default.

Required for real tree:

- module_base=0x...
- game_ptr=0x...
- players_ptr=0x...
- local_player_ptr=0x...
- character_ptr=0x...
- humanoid_ptr=0x...
- walkspeed=<number>

Optional struct offsets (hex bytes):

- off_name=<n>
- off_classname=<n>
- off_parent=<n>
- off_children=<n>
- off_walkspeed=<n>

Other:

- module_size=<n>
- lua_state_candidate=0x...
- lua_state_confidence=<0..100>
- players_confidence=<0..100>
- local_player_confidence=<0..100>
- character_confidence=<0..100>
- humanoid_confidence=<0..100>
- walkspeed_confidence=<0..100>
- walkspeed_ok=true|false
- reason=<text>
- evidence=<text>

## Evidence block keys (turn 10)

Scan summary:

- `regions_scanned`, `bytes_scanned`, `ptrs_checked`, `timed_out`, `elapsed_ms`
- `scan_plan=private_rw_then_image_rw`
- `regions_total`, `committed`, `private_rw`, `image_rw`, `mapped_skipped`,
  `readonly_skipped`, `guard_skipped`, `reserved_skipped`, `other_skipped`
- `regions_detail:` then `region base=0x... size=0x... bucket=0|1 candidates=N name_refs=N`
  (up to 30 regions, the most interesting first)

Pass 1 anchors:

- `anchor_hits=N`
- `anchor_N loc=0x... target=0x... near=lua_newstate|lua_resume`
- `code_anchor_count=N`
- `words_checked=N`
- `candidate_pointers=N` (aligned heap pointers that passed the prefilter)

Pass 2 `lua_State`:

- `lua_state_candidates=N`
- `lua_state_candidate_N=0x... confidence=N layout=1|2 tt=0x.. status=0x..
  selfref=0|1 selfref_off=0x.. frealloc_in_module=0|1 stack=0x.. top=0x..
  ci=0x.. g=0x..` (top 10, each followed by `bytes=` 64 raw bytes)
- `near_miss_count=N`
- `near_miss_N=0x... score=N layout=1|2 why=<failed checks>` (top 10)

Pass 3 instance names:

- `string_cluster_refs=N`, `guard_string_refs=N`
- `instance_name_hits=N`, `instance_candidates=N`
- `string_ref loc=0x... target=0x... text=<name>` (up to 25)
- `inst_candidate_N base=0x... name=<str> name_offset=N hits=N names_near=N`
  (plus `bytes=` 64 raw bytes)

Layout note printed by the scan:

- `luau_layout_assumed: tt+0x00 status+0x03 top+0x08 base+0x10 global+0x18
  ci+0x20 stack_last+0x28 stack+0x30 end_ci+0x38 base_ci+0x40 stacksize+0x48
  nCcalls+0x50 gt+0x58`
- `luau_layout2_fallback: next+0x00 tt+0x08 status+0x0b ... all fields +8`

Progress file `%TEMP%\VortexExec\<PID>\diag.progress` has `phase: ...` lines and
is printed by `VxRun --diag` and `VxDiag.ps1` while the scan runs.

Apply with: `VxRun.exe --apply-diag <path to diag.txt>`
(or place diag.txt next to VxDll.dll and it is read on attach).
