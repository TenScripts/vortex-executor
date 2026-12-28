# Vortex 0.12.0 offsets and notes

Input file: `Vortex.exe` from release `v0.12.0` of `TenScripts/vortex-win`.

- Size: 141,386,752 bytes
- SHA-256: `e36e4da70963e03edee1caf4e5a478231f253a41062f5f7551240daa8165a932`
- PE: x64, image base `0x140000000`, SizeOfImage `0x86e2000`
- RVAs below are from the image base, as in the 0.11.3 notes.

## Why offsets must be re-derived

The 0.11.3 RVAs do not point at the same code in 0.12.0. Bytes read from the
0.12.0 file at the old addresses:

| Old 0.11.3 RVA | Meaning | Bytes at that RVA in 0.12.0 |
|---|---|---|
| `0x68b69c0` | `luau_load` | `c3 83 93 cd bd c0 bd c9 b7 f4 be be c2 12 f7 40 ...` |
| `0x6ddb480` | `lua_resume` | `7b c3 79 b5 08 0b 15 96 56 91 47 8a 5f b7 91 18 ...` |

Neither is a function prologue. A straight shift of the old `lua_resume` RVA by
`0x1ab5150` lands at `0x5326330` in 0.12.0, which does match the resume logic.
Other old RVAs shifted by that amount land inside functions or on data, so the
shift is not a general rule.

## Verified 0.12.0 RVAs

| RVA | Function | Evidence |
|---|---|---|
| `0x5322f90` | `lua_newstate(lua_Alloc, void*)` | Prologue `55 57 56 53 48 83 ec 28 41 b9 50 02 02 00`. Calls the allocator (`call rdi`) with `rcx=ud`, `rdx=0`, `r8=0`, `r9=0x20250` (global_State + state block size in this build). Initializes type/status word `0x0909`, `global_State` fields at `+0x18`, `+0x6d8`, `+0xa0` (hash seed `0x9e3779b9`), calls `0x4de6fa0`. Returns the `lua_State*` in `rax`. |
| `0x5326330` | `lua_resume(lua_State* L, lua_State* from, int nargs)` | Prologue `56 53 48 83 ec 38 0f b6 41 03 48 89 cb 3c 06 ...`. Checks `L->status` at `+3`: accepts `1` or `6` (yield/break), accepts `0` only when `ci` (`+0x20`) equals `base_ci` (`+0x40`); otherwise raises the `"cannot resume dead coroutine"` error string at RVA `0x7d506eb`. Copies the `nCcalls` field from `from` (`rdx+0x50`), sets hook/state fields, and calls `0x4df5c10` then `0x4df5950`. |

Related resume helpers seen nearby (not selected as the public resume entry):

| RVA | Notes |
|---|---|
| `0x53260c0` | Same status check, raises `"cannot resume non-suspended coroutine"` (`0x7d507a0`), drops `nargs` values from the stack and returns status 2 on error. Prologue `56 53 48 83 ec 38 0f b6 41 03 48 89 cb 4d 63 c8 ...`. |
| `0x53265d0` | Four-argument variant (`r9` used); status check and same error string. Prologue `57 56 53 48 83 ec 30 0f b6 41 03 48 89 cb 4c 89 ce ...`. |

These two look like internal resume/auxiliary entry points. Selecting one
without live validation would be unsafe; the executor therefore does not hook
or call into Vortex's VM in this build.

## Target strings in 0.12.0

| String | RVA | Notes |
|---|---|---|
| `instance access requires an active engine entry` | `0x7a128c0` | Referenced at `0x2321634` (`lea rax, [rip+...]`). Engine binding error from the earlier attempt. |
| `missing thread metadata` | `0x5b5d988` | Many references in the engine script-runner region around `0x1920xxx`-`0x193xxxx`. |
| `cannot resume dead coroutine` | `0x7d506eb` | Referenced inside the resume check at `0x5326357`-`0x5326373`. |
| `cannot resume non-suspended coroutine` | `0x7d507a0` | Referenced at `0x53260fc` and again in the helper at `0x53265ff`. |
| `attempt to modify a readonly table` | `0x7d505b8` | Luau error-string region; not needed by this executor. |
| `cannot call a handler while luau is running` | `0x5729d60` | Engine string, not in the Luau VM cluster. |

## Layout facts confirmed for 0.12.0

- `lua_State::status` is the byte at `+0x03` (checked by both resume paths).
- `lua_State::ci` is at `+0x20`, `base_ci` at `+0x40`, `nCcalls` at `+0x50`.
- The single allocation made by `lua_newstate` is `0x20250` bytes. The
  `global_State` in this build occupies `0x6f8` bytes: the return value is
  `block + 0x6f8`. Fields seen at `+0x18` (main thread pointer), `+0x6d8`
  (GC/state flags), `+0xa0` (hash seed), `+0x20250-0x10` (allocation limit
  area).
- The 0.11.3 note said `global_State+0x2f8 == L` for finding the game state.
  That constant must be re-checked against the new `0x6f8` global layout before
  any scan-based main-state discovery is trusted.

## Why this executor does not use these offsets

`VxDll.dll` embeds Luau 0.665 and creates its own state. It does not call or
hook Vortex's `lua_resume` or `lua_newstate`. This is a deliberate design
choice:

- The executor's globals table is writable, so the 0.11.3
  `attempt to modify a readonly table` wrapper problem disappears.
- No second `lua_resume` is ever issued on a yielded game thread.
- The executor works at the main menu, where no game thread calls `lua_resume`.
- Luau errors are caught by `lua_pcall` in the worker and cannot unwind Vortex's
  thread.

The offsets above are kept for a later native bridge into Vortex's live
instance tree. A bridge must be validated on a real running Vortex process (or
a Windows runner with a GPU/desktop) before it is enabled.

## Reproducing

`tools/analyze_offsets.py <Vortex.exe>` checks the PE hash and prints the bytes
at the old RVAs, the prologues of the verified RVAs, and the string RVAs. It
uses `pefile`, `capstone` and `numpy` only for static analysis; it never runs
Vortex.
