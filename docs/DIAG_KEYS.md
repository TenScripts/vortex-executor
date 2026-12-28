# diag.txt keys (offset bootstrap)

VxRun --diag / VxDll worker writes these keys (one per line, key=value).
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

New evidence keys (printed in the evidence: block, not top-level):
- regions_scanned=<n>
- bytes_scanned=<n>
- ptrs_checked=<n>
- timed_out=0|1
- lua_state_candidates=<n>
- lua_state_candidate_N=0x... confidence=<0..100>
- instance_name_hits=<n>
- instance_candidates=<n>
- inst_candidate_N base=0x... name=<str> name_offset=<n> hits=<n>

Apply with: VxRun.exe --apply-diag <path to diag.txt>
(or place diag.txt next to VxDll.dll and it is read on attach).
