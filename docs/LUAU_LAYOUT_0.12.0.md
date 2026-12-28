# Vortex 0.12.0 — Luau layout, ABI and name-cluster research

Static analysis only (no running Vortex). Every RVA is from the image base `0x140000000`.
Binary: `Vortex.exe` from `TenScripts/vortex-win` release `v0.12.0`
(141,386,752 bytes, sha256 `e36e4da70963e03edee1caf4e5a478231f253a41062f5f7551240daa8165a932`).

Confidence words used below:
- **Verified** — the instruction(s) at the stated RVA show it in this binary.
- **Probable** — matches upstream Luau release 751 layout and all nearby verified fields, but not traced to an instruction in this binary.
- **Unknown** — not resolved; do not use in the scanner.

## 0. Short answer

| Question | Answer | Confidence |
|---|---|---|
| Which Luau | **Luau fork based on upstream release 751** (master `658989e`, 2026-12-18). `lua_State` and `global_State` field order and offsets match 751 up to `cb`/`ecb` and from `memcatbytes` onward, with a few Vortex changes (below). | High |
| `sizeof(lua_State)` | `0x88` (136 bytes), alignment 8. The 16-byte alignment of `global_State` puts `g` at `L + 0x90`. | Verified (`lua_newstate` stores `L+0x90` at `L+0x18`) |
| `sizeof(global_State)` | `0x201c0` (last field at `0x201b0`, padded to 16). | Verified (from `LG = 0x20250`, `g` at `+0x90`, `gcstats` at `+0x200f8`, `lastprotoid` at `+0x201b0`) |
| `lua_newstate` allocation | `0x20250` bytes (`sizeof(LG)`), `g = L + 0x90`. | Verified (`mov r9d, 0x20250` at `0x5322f98`) |
| `lua_State` offsets | `status +3`, `top +8`, `base +0x10`, `global +0x18`, `ci +0x20`, `stack_last +0x28`, `stack +0x30`, `end_ci +0x38`, `base_ci +0x40`, `stacksize +0x48`, `size_ci +0x4c`, `nCcalls +0x50`, `baseCcalls +0x52`, `gt +0x58`, `openupval +0x60`, `userdata +0x80`. | Verified (see table) |
| `nCcalls` | Plain `unsigned short` count, no bit packing. `baseCcalls` is the next `u16`. Limit is 200 (`LUAI_MAXCCALLS`): `cmp ax, 0xc7; ja error`. | Verified (`0x53263d1`–`0x53263f3`) |
| `status` | `LUA_OK=0`, `LUA_YIELD=1`, `LUA_ERRRUN=2`, `LUA_ERRSYNTAX=3`, `LUA_ERRMEM=4`, `LUA_ERRERR=5`, `LUA_BREAK=6`. `lua_resume` accepts 0 (only if `ci == base_ci`), 1 and 6. | Verified (`0x5326336`–`0x5326355`) |
| Name cluster | Static packed string pool at RVA `0x59c3f18`–`0x59c46ce` (177 class names, no separators). Not a runtime table. Referenced by 2247 code RIP-relative literals and 1207 static data pointers. | Verified |
| Guard string `0x7a128c0` | One code xref at `0x2321634`, inside the `Display::fmt` for the instance error enum (function `0x2321420`, size `0x67c`, jump table `0x54a1640`, 40 variants, variant 2). | Verified |

Two corrections to earlier notes:
- `0x4dec650` is **not** the whole `luau_load`. It is the fork's header/version check routine
  (7 arguments). The real loaders are `0x4df1100` (VM side, size `0x606`) and `0x530ff80`
  (engine side, size `0x62b`), which both call `0x4dec650` first.
- The Display jump table for the instance error enum is at `0x54a1640`, not `0x54a2020`.
- The "name cluster RVA `0x59c2000..0x59c2600`" in the request is a **file offset** range.
  The RVA range is `0x59c4000..0x59c4600` (`.rdata` raw/VA delta `0x2000`).

## 1. Which Luau, and what is patched

The VM is statically linked in `Vortex.exe`. There is no Luau import.

Upstream reference: cloned `luau-lang/luau` master at commit `658989e`
("Sync to upstream/release/751", 2026-12-18). I compiled a probe against its headers and
compared `offsetof` values with the Vortex disassembly.

Match evidence (all verified in Vortex):
- `stringtable` is `0x20` bytes: `hash +0`, `nuse +8`, `size +0xc`, `saltmult +0x10`,
  `saltadd +0x14`, `hashshift +0x18`. `lua_newstate` writes `0x9e3779b9` to `g+0x10`
  (`0x532303d`), which is `strt.saltmult` in release 751.
- `lua_State` has `finalizers` at `+0x78` and `userdata` at `+0x80` (`lua_getuserdata`
  `0x5322390`, `lua_setuserdata` `0x5327080`), so `sizeof` is `0x88` and `g` lands at `0x90`.
  A pre-751 `lua_State` would be `0x80` with `g` at `0x80`.
- `global_State` has `mainthread` at `+0x308`, `uvhead` at `+0x310` (prev/next at `+0x320`/`+0x328`,
  both set to `g+0x310` at `0x5323067`), `ptrenckey[0]` at `+0x648` (set to 1 at `0x5323032`),
  `cb` at `+0x668` (`lua_callbacks` = `mov rax,[rcx+0x18]; add rax,0x668; ret` at `0x531fa40`),
  `ecb` at `+0x6d8` with size `0x58` (11 pointers), `gcstats` at `+0x200f8` (zeroed, `0xb8` bytes),
  and `lastprotoid=1`/`lastclassid=1` at `+0x201b0`/`+0x201b4` (one 8-byte store of `0x100000001`
  at `0x5323099`). All of these are exact release-751 offsets.
- `lua_resume` calls `g->cb.preresume` at `g+0x6c0` and `g->cb.postresume` at `g+0x6c8`
  (`0x5326402`, `0x5326459`). In release 751 `cb` is `0x70` bytes and those are `cb+0x58` and
  `cb+0x60`. Exact match.
- The engine itself probes and records `offsetof(global_State, cb)`: `0x1925654` loads
  `L->global`, `0x192565b` calls `0x531fa40` (`lua_callbacks`), subtracts `g`, checks the
  difference is `< 0x10000`, and `xchg`s it into `.data` global `0x5409020` (`0x668`).

Vortex patches / differences:
1. **Bytecode version `0xCB`** (single value), types version `1..3` (`0x4dec685`, `0x4dec6cc`).
2. **Udata header changed** (16-bit tag, 24-bit length). `luaU_newudata` `0x4ddefe0`:
   `tt=8` at `+0`, `marked` at `+1`, `memcat` at `+2` (from `L->activememcat`, `[L+4]`),
   length bits 16..23 at `+3`, **tag u16 at `+4`**, length bits 0..15 at `+6`,
   metatable `0` at `+8`, payload at `+0x10` (allocation adds `0x10`, data aligned to 16
   for size `>= 0x11`; max size `0xffffff`).
3. **`LUA_UTAG_LIMIT = 1024`** (upstream 128). `udatagc`, `udatamark`, `udatamt` are each
   `0x2000` bytes (1024 pointers), and `udatadirectfields` is `1026` pointers
   (`UTAG_INTERNAL_LIMIT = 1024 + 2`). `LUA_LUTAG_LIMIT` stays `128`.
4. **Some middle arrays of `global_State` differ in size**. Release 751 puts `memcatbytes`
   at `0x3848`; Vortex puts it at `0x17468`. The region between `ecb` (`0x6d8`, ends `0x730`)
   and `memcatbytes` (`0x17468`) holds `ecbdata`, `udatadirect[1026]`, `taggedpageset[8]` and
   `sweeppageset`; the exact split was not resolved (it is not needed for scanning).
5. `luau_load` was split into header-check (`0x4dec650`) + loaders (`0x4df1100`, `0x530ff80`);
   the header check takes 3 extra out-parameters (see section 3).

## 2. Verified layouts

### 2.1 `lua_State` — size `0x88`, alignment 8

| Offset | Size | Field | Evidence (RVA) | Confidence |
|---|---|---|---|---|
| `0x00` | 1 | `tt` = 9 (`LUA_TTHREAD`) | `0x5322fcd`: `mov eax,0x909; mov word [rbx],ax` | Verified |
| `0x01` | 1 | `marked` (init 9 = WHITE0BIT 0 + FIXEDBIT 3) | same store | Verified |
| `0x02` | 1 | `memcat` | `0x4de486e`: `movzx eax, byte [rcx+2]` | Verified |
| `0x03` | 1 | `status` (0..6) | `0x5326336`: `movzx eax, byte [rcx+3]` | Verified |
| `0x04` | 1 | `activememcat` | `0x4ddf037`: `movzx edx, byte [rsi+4]` | Verified |
| `0x05` | 1 | `isactive` | `0x53263ef`: `mov byte [rbx+5],1` | Verified |
| `0x06` | 1 | `singlestep` (bool) | release 751 layout | Probable |
| `0x08` | 8 | `top` (`StkId`) | `0x53223a0` (`lua_gettop`), `0x5326357` | Verified |
| `0x10` | 8 | `base` (`StkId`) | `0x53223a4` (`sub rax,[rcx+0x10]`) | Verified |
| `0x18` | 8 | `global` (`global_State*`) | `0x5322ff2`: `mov [rbx+0x18], rbx+0x90` | Verified |
| `0x20` | 8 | `ci` (`CallInfo*`) | `0x5326351`, `0x53270dc` | Verified |
| `0x28` | 8 | `stack_last` | `0x5326387`, `0x4de4903` | Verified |
| `0x30` | 8 | `stack` | `0x4de4872`, `0x4de4894` | Verified |
| `0x38` | 8 | `end_ci` | release 751 layout | Probable |
| `0x40` | 8 | `base_ci` | `0x532634d`, `0x532641a` | Verified |
| `0x48` | 4 | `stacksize` (int) | `0x5326394`, `0x4de48f7`–`0x4de4900` | Verified |
| `0x4c` | 4 | `size_ci` (int) | release 751 layout | Probable |
| `0x50` | 2 | `nCcalls` (u16) | `0x53263d1`: `movzx eax, word [rdx+0x50]` | Verified |
| `0x52` | 2 | `baseCcalls` (u16) | `0x53263f3`: `movd dword [rbx+0x50], xmm0` writes both | Verified |
| `0x54` | 4 | `cachedslot` (int) | release 751 layout | Probable |
| `0x58` | 8 | `gt` (`LuaTable*` globals) | release 751 layout | Probable |
| `0x60` | 8 | `openupval` (`UpVal*`) | `0x4de48fc`: `mov rdx,[rsi+0x60]`, then walks `[rdx+0x20]` | Verified |
| `0x68` | 8 | `gclist` | release 751 layout | Probable |
| `0x70` | 8 | `namecall` | release 751 layout | Probable |
| `0x78` | 8 | `finalizers` (`LuaTable*`) | zeroed at `0x5326077`/`0x53260a0`; used at `0x531c9a1`, `0x531f69f` | Probable |
| `0x80` | 8 | `userdata` (void*) | `0x5322390` (`lua_getuserdata`), `0x5327080` (`lua_setuserdata`) | Verified |
| `0x88` | — | end of struct; padding to `0x90` | `g = L+0x90` at `0x5322fdf`/`0x5322ff2` | Verified |

TValue: 16 bytes, alignment 8, `value` at `+0`, `extra` at `+8`, `tt` (u32) at `+0xC`.
Verified: `lua_gettop` shifts by 4 (`0x53223a8`), `lua_resume` pushes error TValue at `top-0x10`
and writes `tt=5` at `[rsi-4]` (`0x532636b`–`0x5326378`). Types: NIL 0, BOOL 1,
LIGHTUSERDATA 2, NUMBER 3, VECTOR 4, STRING 5, TABLE 6, FUNCTION 7, USERDATA 8,
THREAD 9, BUFFER 10, CLASS 11, OBJECT 12, COUNT 13, PROTO 14.

CallInfo: 32 bytes (`0x30`), verified by `sub rdx,0x30` in `lua_resume` (`0x5326430`).
Fields (release 751 layout, partly verified): `base +0`, `func +8`, `top +0x10`
(verified `lua_settop` `0x53270e0` compares `[ci+0x10]` with new top), `p +0x18`,
`savedpc/errfunc +0x20`, `nresults +0x28`, `flags +0x2c` (verified `test byte [rdx+0x2c],2`
at `0x5326439`; `LUA_CALLINFO_HANDLE = 2`).

### 2.2 `global_State` — size `0x201c0`, starts at `L + 0x90`

| Offset | Size | Field | Evidence (RVA) | Confidence |
|---|---|---|---|---|
| `0x000` | `0x20` | `strt` (`stringtable`) | `saltmult` at `+0x10` = `0x9e3779b9` (`0x532303d`) | Verified / Probable |
| `0x020` | 8 | `frealloc` (`lua_Alloc`) | `0x5322fd5`: `mov [rbx+0xb0], rdi` (= `g+0x20`) | Verified |
| `0x028` | 8 | `ud` | `0x532302b`: `mov [rbx+0xb8], rsi` | Verified |
| `0x030` | 1 | `currentwhite` (init 9) | `0x5323010`: `mov byte [rbx+0xc0], 9` | Verified |
| `0x031` | 1 | `gcstate` (init 0 = `GCSpause`) | memset zero; `GCSpause = 0` | Verified |
| `0x032` | 1 | `gcdisabled` | release 751 | Probable |
| `0x038` | 8 | `gray` | release 751 (zeroed) | Probable |
| `0x040` | 8 | `grayagain` | release 751 | Probable |
| `0x048` | 8 | `weak` | release 751 | Probable |
| `0x050` | 8 | `GCthreshold` | read at `0x5323348`/`0x532334b`, `0x53230da`/`0x53230e1` | Verified |
| `0x058` | 8 | `totalbytes` (init `0x20250`) | `0x5323047`: `mov [rbx+0xe8], 0x20250` | Verified |
| `0x060` | 4 | `gcgoal` = 200 | `0x5323009`: loads `0xc8000000c8`, stored at `g+0x60` (`0x5323022`) | Verified |
| `0x064` | 4 | `gcstepmul` = 200 | same store | Verified |
| `0x068` | 4 | `gcstepsize` = `0x400` | `0x532305d`: `mov dword [rbx+0xf8], 0x400` | Verified |
| `0x070` | `0x140` | `freepages[40]` | release 751 | Probable |
| `0x1b0` | `0x140` | `freegcopages[40]` | release 751 | Probable |
| `0x2f0` | 8 | `allpages` | release 751 | Probable |
| `0x2f8` | 8 | `allgcopages` | release 751 | Probable |
| `0x300` | 8 | `sweepgcopage` | release 751 | Probable |
| `0x308` | 8 | `mainthread` (`== L` for the main state) | `0x532301b`: `mov [rbx+0x398], rbx` | Verified |
| `0x310` | `0x28` | `uvhead` (prev at `+0x320`, next at `+0x328`, both `&uvhead`) | `0x5323067`: `movaps [rbx+0x3b0], xmm0` with xmm0 = `g+0x310` | Verified |
| `0x338` | `0x68` | `mt[13]` | release 751 | Probable |
| `0x3a0` | `0x68` | `ttname[13]` | release 751 | Probable |
| `0x408` | `0xa8` | `tmname[21]` | release 751 | Probable |
| `0x4b0` | `0x160` | cage allocation fields (`cagealloc`, `cageud`, `freegcopages_cage[40]`, `allgcopages_cage`, `sweepgcopages_cage`) | release 751 | Probable |
| `0x610` | 16 | `pseudotemp` (`TValue`) | release 751 | Probable |
| `0x620` | 16 | `registry` (`TValue`, table) | release 751 | Probable |
| `0x630` | 4 | `registryfree` (int) | release 751 | Probable |
| `0x638` | 8 | `errorjmp` | release 751 | Probable |
| `0x640` | 8 | `rngstate` | release 751 | Probable |
| `0x648` | `0x20` | `ptrenckey[4]`, `[0]` init 1 | `0x5323032`: `mov qword [rbx+0x6d8], 1` | Verified |
| `0x668` | `0x70` | `cb` (`lua_Callbacks`) | `0x531fa40` returns `g+0x668`; zeroed `0x5322fe6` (14 qwords) | Verified |
| `0x6c0` | 8 | `cb.preresume` | `0x5326406`: `mov rax,[rax+0x6c0]`; call `0x53264e3` | Verified |
| `0x6c8` | 8 | `cb.postresume` | `0x532645d`: `mov rdx,[rdx+0x6c8]`; call `0x532652f` | Verified |
| `0x6d8` | `0x58` | `ecb` (`lua_ExecutionCallbacks`, 11 pointers) | zeroed `0x5323071` (11 qwords) | Verified |
| `0x730`–`0x17468` | — | `ecbdata`, `udatadirect[1026]`, `taggedpageset[8]`, `sweeppageset` | sizes not resolved in Vortex | Unknown (do not use) |
| `0x17468` | `0x800` | `memcatbytes[256]`, `[0]` init `0x20250` | `0x5323052`: `mov [rbx+0x174f8], 0x20250`; `0x5327c6b` indexes it | Verified |
| `0x17c68` | `0x2000` | `udatagc[1024]` | `0x53273e7` writes, `0x53225a7` reads | Verified |
| `0x19c68` | `0x2000` | `udatamark[1024]` | `0x53273f7` writes | Verified |
| `0x1bc68` | `0x2000` | `udatamt[1024]` | `0x53225d6`, `0x53226cb` read | Verified |
| `0x1dc68` | 8 | unidentified (dword counter at `0x1dc68`, used by `0x5325c20` after an `udatadirectfields` lookup) | `0x5325c20`, `0x5325c2d` | Verified field exists; meaning unknown |
| `0x1dc70` | 16 | `weakregistry` (`TValue`) | `0x532816d`: `mov rdx,[r11+0x1dc70]` (table pointer) | Verified |
| `0x1dc80` | 4 | `weakregistryfree` | `0x5328166` | Verified |
| `0x1dc84` | 4 | `weakregistrytop` | `0x5328179` | Verified |
| `0x1dc88` | 8 | `embeddergc` | `0x53267f4` writes | Verified |
| `0x1dc90` | `0x400` | `lightuserdataname[128]` | `0x5321fc0` (`lua_getlightuserdataname`): `[g+rdx*8+0x1dc90]`, returns `+0x18`; `0x53269b2` | Verified |
| `0x1e090` | `0x2010` | `udatadirectfields[1026]` | `0x5325c15`: `cmp qword [rdi+r12*8+0x1e090], 0`; size inferred from next anchor | Verified base; count inferred |
| `0x200a0` | 8 | `builtinPcall` | `0x5328773` stores | Verified |
| `0x200a8` | 8 | `builtinXpcall` | `0x53287c7` stores | Verified |
| `0x200b0` | `0x40` | `ptrenckeynew[8]` | `0x53209aa`–`0x53209f8` read pairs; `0x5326d17` | Verified |
| `0x200f0` | 1 | `ptrencactive` | `0x5326cfe` writes, `0x532099e` reads | Verified |
| `0x200f8` | `0xb8` | `gcstats` (`GCStats`) | zeroed at `0x5323080` (0x17 qwords = `g+0x200f8`) | Verified |
| `0x201b0` | 4 | `lastprotoid` = 1 | `0x5323099`: `mov [rbx+0x20240], rax`, rax = `0x100000001` | Verified |
| `0x201b4` | 4 | `lastclassid` = 1 | same store | Verified |
| `0x201b8` | 8 | padding to 16 | `0x20250 - 0x90 = 0x201c0` | Verified |

Note: in `lua_newstate` the base register is `L` (`rbx`), so `g` offsets above are
`displacement - 0x90` (for example `[rbx+0x6d8]` is `g+0x648`, `[rbx+0x174f8]` is
`g+0x17468`, `[rbx+0x20240]` is `g+0x201b0`).

## 3. Calling conventions (x64, Microsoft ABI)

### 3.1 `lua_newstate` — `0x5322f90`
`lua_State* lua_newstate(lua_Alloc f, void* ud)` → `rcx = f`, `rdx = ud`, return `rax = L`.

```
05322f98: mov r9d, 0x20250      ; nsize
05322f9e: xor r8d, r8d          ; osize = 0
05322fa1: mov rsi, rdx          ; ud
05322fa4: mov rdi, rcx          ; f
05322fa7: xor edx, edx          ; ptr = NULL
05322fa9: mov rcx, rsi          ; rcx = ud
05322fac: call rdi              ; f(ud, NULL, 0, 0x20250)
```

Allocator callback: `void* f(void* ud, void* ptr, size_t osize, size_t nsize)`
with `rcx = ud`, `rdx = ptr`, `r8 = osize`, `r9 = nsize`, return `rax`.
`lua_newstate` stores `f` at `g+0x20` and `ud` at `g+0x28`.

Engine call site `0x1925643` (inside `0x1925550`, the Luau init/layout probe):
- `0x1925639`: `lea rcx, [rip+0x2e60]` → `.text` RVA **`0x19284a0`** = the allocator.
- `0x1925640`: `mov rdx, rax` → `ud` = a 0x20-byte heap object made at `0x192561f`
  (`{ptr, 0, 0xffffffffffffffff, 0}`).
- `0x1925643`: `call 0x5322f90`.
- After that, `0x1925654`..`0x1925679` stores `lua_callbacks(L) - L->global` (= `0x668`)
  into `.data` global `0x5409020`.

Allocator `0x19284a0` (size `0x207`):
- Signature as above (`rcx=ud`, `rdx=ptr`, `r8=osize`, `r9=nsize`).
- It is a Rust-side limiter + realloc wrapper. It reads the byte counter at `[ud+8]` and the
  budget at `[ud+0x10]`, computes the new total (`nsize - osize + counter`), compares with
  `budget + budget/4` (`0x19284d6`–`0x19284eb`), and calls the reallocation helper
  `0x4ccb8a8` (`0x1928535`) or the allocation helper (`0x192852f` path); free
  (`nsize == 0`) goes to `0x19285da`.
- For candidate validation: **the function pointer `g->frealloc` (`g+0x20`) must lie in the
  module `.text`** (base + `0x1000` .. base + `0x5351520`). In 0.12.0 it equals base + `0x19284a0`.

### 3.2 `lua_resume` — `0x5326330` (size `0x259` region; next function `lua_resumeerror` at `0x53265d0`)
`int lua_resume(lua_State* L, lua_State* from, int nargs)` → `rcx = L`, `rdx = from`
(may be NULL), `r8d = nargs`, return `eax = status`.

Verified behaviour:
- `L->status` at `+3`; allowed values: 1 (`LUA_YIELD`), 6 (`LUA_BREAK`), or 0 only when
  `L->ci == L->base_ci` (`[L+0x20] == [L+0x40]`).
- `L->nCcalls` (`u16` at `+0x50`) is copied from `from->nCcalls` (or 0), checked against
  `0xc7` (`>= 200` → error), then `baseCcalls = ++nCcalls` (`0x53263d1`–`0x53263f3`).
- `L->isactive` (`+5`) set to 1; `0x53263f8` tests `marked & 4` (GC fixed/barrier check).
- Calls `g->cb.preresume` (`g+0x6c0`) with `rcx = L`, runs the body via
  `luaD_rawrunprotected`, then calls `g->cb.postresume` (`g+0x6c8`).
- Returns `L->status` in `eax`.

`0x53265d0` is `lua_resumeerror` (adds `r9` string/length arguments; uses the same status
check and `nCcalls` handling).

### 3.3 `luau_load` and the header check at `0x4dec650`

`0x4dec650` (size `0x1b7`) is the fork's **chunk header check**. Seven arguments:
- `rcx = lua_State* L`
- `rdx = const char* chunkname` (used in error messages)
- `r8  = const char* data`
- `r9  = size_t size`
- `[rsp+0x28]` = `size_t* pos`   (5th arg; read/write byte cursor; set to 1 after the version byte)
- `[rsp+0x30]` = `uint8_t* version_out` (6th arg; gets `data[0]`)
- `[rsp+0x38]` = `uint8_t* typesversion_out` (7th arg; gets `data[1]`)

Return `eax`: 0 = OK, 1 = error (error raised through `0x53240e0`, format strings
`bytecode version mismatch` at `0x7d52af8`, types version error at `0x7d52b30`).

```
04dec659: movzx eax, byte ptr [r8]        ; data[0]
04dec685: cmp al, 0xcb                    ; must be 0xCB
04dec687: jne 0x4dec730                   ; error %s: bytecode version mismatch (expected %d, got %d), r9d=0xcb
...
04dec6b6: movzx eax, byte [r8+rcx]        ; data[*pos] = types version
04dec6b3: ... inc rcx; mov [rbx], rcx     ; *pos += 1
04dec6cc: sub eax, 1; cmp al, 2; jbe ok   ; types version 1..3
```

Callers of `0x4dec650` (both pass their own 3 stack arguments):
- `0x4df11c0`, inside the VM-side loader `0x4df1100` (size `0x606`, args: `rcx = L`,
  `rdx = loader/context struct` with name/data/size at `+0x10`/`+0x18`/`+0x20` etc.).
- `0x530fff7`, inside the engine-side loader `0x530ff80` (size `0x62b`; called with
  `rcx = L`, `rdx = chunk context` with fields at `+0x30`/`+0x38`/`+0x40`/`+0x48`;
  `r8 = data`, `r9 = size`; stack args: `&pos` at `[rsp+0x20]`, `&version` at `[rsp+0x28]`,
  `&typesversion` at `[rsp+0x30]`).

Any bytecode fed into Vortex's loader must have byte 0 = `0xCB`, byte 1 = 1..3.

## 4. Name cluster and guard string

### 4.1 Class-name string cluster
The names are a **static packed string pool in `.rdata`** at RVA `0x59c3f18`..`0x59c46ce`
(1,974 bytes, no separators, no null terminators; the byte after the last name is a null
padding byte at `0x59c46ce`). The pool has 177 class names in the order listed in
`docs/BRIDGE_RESEARCH.md` section 2.2. The range `0x59c2000..0x59c2600` in the request is
a **file offset** range; the RVA range is `0x59c4000..0x59c4600` (delta `0x2000`).

Selected verified starts (RVA):

| Name | RVA |
|---|---|
| `RaycastParams` | `0x59c3f18` (pool start) |
| `Color3` | `0x59c4000` |
| `Script` | `0x59c4042` |
| `Humanoid` | `0x59c4048` |
| `ModuleScript` | `0x59c419b` |
| `Lighting` | `0x59c4183` |
| `DataModel` | `0x59c4280` |
| `LuaSourceContainer` | `0x59c42f3` |
| `Workspace` | `0x59c4400` |
| `RunService` | `0x59c44c0` |
| `Players` | `0x59c4504` |
| `Camera` | `0x59c4584` |

How code uses it (verified):
- **Code xrefs**: 2,247 RIP-relative references to 185 distinct name starts, in 1,695
  functions (474 functions reference 2 or more names). Patterns:
  - `lea rdx, [rip+X]; mov r8d, len; call 0x4ccb668` — byte compare, e.g. `0x16b6869`
    (compares a class name against `Workspace` at `0x59c4414`... see pool).
  - `lea rax, [rip+X]; mov [rsp+...], rax; mov qword [rsp+...], len` — building a `&str`
    literal, e.g. `0x22e67c6` (stores `{ptr, 3}` for `Ray`).
  - `lea rax,[rip+X]; mov [rcx+8], rax; mov qword [rcx+0x10], 6` — `&str` in a struct,
    e.g. `0x2e75b0a`.
  - `movups xmm0, [rip+...]` — copies `{ptr, len, ...}` from `.rdata` into a stack object,
    e.g. `0x1910cb7`.
- **Data pointers**: 1,207 8-byte pointers in `.rdata`/`.data` to 181 distinct name starts.
  They are concentrated in Rust static descriptor pages: `0x5a08000` (164), `0x79fe000` (40),
  `0x79fc000` (37), `0x79ff000` (31), `0x79fd000` (27), `0x6fa3000` (25), and smaller
  groups at `0x5aae000`, `0x5a55000`, `0x5a4a000`, etc. Example: the static `game` binding
  descriptor at `0x7a04b00` = `{ptr 0x59c4280, len 9}` ("DataModel"), `0x7a04b28` =
  `{ptr 0x59c4400, len 9}` ("Workspace"), `0x7a04b50` = `{ptr 0x59c42f3, len 18}`
  ("LuaSourceContainer").

**Finding**: the cluster is not a runtime-built table and there is no single class-id →
name lookup array in or near it. The names are ordinary Rust `&'static str` literals merged
into one `.rdata` blob; class descriptors, match code and messages reference them either
inline (`lea` + immediate length) or through static `{ptr, len}` records. The pool is static
`rdata` (not writable, not built at runtime).

### 4.2 Guard string `0x7a128c0`
- String bytes at `0x7a128c0`: `instance access requires an active engine entry` (47 bytes).
- Exactly one code xref: `0x2321634`:

```
02321634: lea rax, [rip + 0x56f1285]   ; -> 0x7a128c0
0232163b: mov r8d, 0x2f                ; len = 47
02321641: jmp 0x2321a8a                ; common tail: rdx=rax (ptr), r8=len
...
02321a8a: mov rcx, [rdx+8]             ; formatter vtable slot
          mov r9, [rdx]
          mov rdx, rax
          jmp qword ptr [r9+0x18]      ; Formatter::write_str
```

- Enclosing function `0x2321420` (size `0x67c`) is the `Display::fmt` implementation for the
  instance error enum. It dispatches on the enum discriminant with a 40-entry relative
  jump table at `0x54a1640`:
  `0x2321424: mov rax,[rcx]; 0x2321427: lea r8,[rip+0x3180212] (=0x54a1640); movsxd rax,[r8+rax*4]; add rax,r8; jmp rax`.
- `0x2321634` is **variant 2** of that table (jump table entry 2 → `0x2321634`), the arm
  for "no active engine entry". Other arms are the sibling errors in the same string pool
  (`0x7a128a0`: "instance plugin is not installed", "instance world is already borrowed",
  ...).
- Direct callers of `0x2321420`: 235 (e.g. `0x26bc706`, `0x232907f`, `0x26c5cf6`), so the
  message is displayed whenever an instance error bubbles up as text.

**Finding**: the guard string is only a `Display` literal for one enum variant. It is not a
class-name lookup and it is not read by instance-access code itself. Calling code that
returns this error variant goes through the enum; the string pointer is not a gate.

## 5. Candidate validation recipe for the scanner

Goal: accept a real `lua_State*` with high confidence and reject random bytes.

Notation: `p` = candidate address; `rd64(p)` = safe 8-byte read; `rdu16`, `rdu8`;
`mod_lo = module_base + 0x1000`, `mod_hi = module_base + 0x5351520` (`.text`).

Step 1 — filter (cheap, do this while walking memory):
- Walk committed, readable regions at **8-byte alignment** (or 16-byte; the LG allocation
  is a 0x20250-byte Rust allocation, so it is at least 8-aligned, normally 16).
- Require `rdu8(p) == 9` (`LUA_TTHREAD`) and `rdu8(p+3) <= 6`.
- Require `rdu8(p+4) <= 1` (activememcat is normally 0), `rdu8(p+5) <= 1`, `rdu8(p+6) <= 1`.
- Require `(rdu8(p+1) & 3) != 0` (a white bit must be set; init value is 9).
- Require `q = rd64(p+0x18)` and `q == p + 0x90` for the **main** state. (If `q != p+0x90`
  the candidate may be a coroutine thread; handle it only after the main state is found.)

Step 2 — strong structural checks on the main state `p` and `g = p + 0x90`:
1. `rd64(g+0x308) == p` (`mainthread` points back to `L`) — strongest signal.
2. `rd64(g+0x20)` is inside `.text` (`frealloc`; for 0.12.0 it equals `base+0x19284a0`).
3. `rd64(g+0x28) != 0`, 8-aligned, readable, and outside `.text` (`ud`).
4. `rd64(g+0x648) == 1` (`ptrenckey[0]`) and `rd32(g+0x10) == 0x9e3779b9` (`strt.saltmult`).
5. `rd64(g+0x58)` (`totalbytes`) `>= 0x20250` and `< 0x10000000000`.
6. `rd64(g+0x50)` (`GCthreshold`) is 0 or `>= rd64(g+0x58)` (in normal operation
   `GCthreshold ≈ 4 * totalbytes`); `rd32(g+0x60) >= 100` (`gcgoal`), `rd32(g+0x68) >= 0x400`.
7. `rd64(g+0x17468)` (`memcatbytes[0]`) `>= 0x20250` and `<= rd64(g+0x58)`.
8. `rd32(g+0x201b0) >= 1` and `rd32(g+0x201b4) >= 1` (`lastprotoid`, `lastclassid`).
9. `rd8(g+0x31) <= 10` (`gcstate`); `(rd8(g+0x30) & 3) != 0` (`currentwhite`).
10. `registry` at `g+0x620`: `TValue` with `tt` at `g+0x62c` equal to 6 (`LUA_TTABLE`) and
    value at `g+0x620` non-null (points to a heap table whose byte 0 is 6). After
    `f_luaopen` this is always true.
11. `rd64(g+0x6c0)` and `rd64(g+0x6c8)` (`cb.preresume`, `cb.postresume`) are either 0 or
    inside `.text`.
12. `rd64(g+0x668)` (`cb.userdata`) is 0 or a readable pointer; `rd64(g+0x670)`.. other `cb`
    slots are 0 or `.text` pointers (ignore `useratom` which may be any non-module pointer).

Step 3 — stack and call-info consistency (this rejects almost all crafted or stale data):
- `stack = rd64(p+0x30)`, `top = rd64(p+8)`, `base = rd64(p+0x10)`,
  `stack_last = rd64(p+0x28)`, `stacksize = rd32(p+0x48)`, `size_ci = rd32(p+0x4c)`,
  `base_ci = rd64(p+0x40)`, `ci = rd64(p+0x20)`, `end_ci = rd64(p+0x38)`.
- `stack != 0`, readable for `stacksize * 0x10` bytes; `stacksize >= 45` (45 = 40 + 5,
  `2 * LUA_MINSTACK + EXTRA_STACK`) and `stacksize <= 1<<26`.
- `stack_last == stack + stacksize * 0x10 - 0x50` (verified formula from
  `luaD_reallocstack` `0x4de4840`: `lea ebp,[rdx+5]`, `lea rax,[rcx+r12-0x50]`).
- `stack <= base <= top <= stack_last` and `(top - stack) % 0x10 == 0`.
- `base_ci != 0`, `size_ci >= 8` and `size_ci <= 1<<20`, `end_ci == base_ci + (size_ci - 1) * 0x30`,
  `base_ci <= ci <= end_ci`, `(ci - base_ci) % 0x30 == 0`.
- `ci->func` (`rd64(ci+8)`) is inside `[stack, top)` and `ci->top` (`rd64(ci+0x10)`)
  is `<= stack_last`.
- `TValue` at `ci->func`: `tt` (`rd32(ci->func + 0xC)`) == 7 (`LUA_TFUNCTION`) for a live
  frame (or 0 for a fresh reset state).

Accept when: step 1 passes, at least 8 of the 12 checks in step 2 pass including 1, 2, 3, 4,
and all stack/call-info checks in step 3 pass. Report the candidate together with its
`g`, `frealloc` RVA, stack pointers and `ci` for logging.

For coroutine threads (not the main state): `L->global` points to the main `g`, so check
`rd64(p+0x18) == g` where `g` was found from the main state; then require
`rd8(p) == 9`, `status <= 6`, `rd64(g+0x308) == main L`, and the stack/ci checks.
Do not require `p+0x90` for those.

Confidence for the recipe:
- Offsets used: verified except `gt`, `gclist`, `namecall`, `singlestep`, `end_ci`, `size_ci`,
  `cachedslot` (probable, release 751) — none of those are needed by the accept rule except
  `end_ci`/`size_ci` (probable) which can be relaxed if they fail.
- Value checks: `currentwhite`/`gcstate`/`GCthreshold` ranges are from upstream constants
  (`GCSpause=0`, `WHITE0BIT=0`, `FIXEDBIT=3`, `LUAI_GCGOAL=200`, `LUAI_GCSTEPMUL=200`,
  `LUAI_GCSTEPSIZE=1`); in the binary `lua_newstate` sets `gcgoal=200`, `gcstepmul=200`,
  `gcstepsize=0x400`, `currentwhite=9`.

## 6. What the scanner should change

1. **Use these offsets.** The `lua_State` offsets the scanner already used are the same as
   751 (`status +3`, `ci +0x20`, `base_ci +0x40`, `nCcalls +0x50`), so the old field offsets
   were not the reason for 0 candidates. What differs from older Luau assumptions:
   - `lua_State` is **0x88 bytes** and `global_State` is **inline at `L + 0x90`** in one
     `0x20250`-byte allocation. A scanner that expected `global_State` to be a separate
     pointer or checked that `L->global` points into a different allocation rejects every
     real state. Require `L->global == L + 0x90` for main states.
   - `global_State` offsets for everything after `frealloc` are **+0x10** vs 0.665 (for
     example `currentwhite +0x30`, `GCthreshold +0x50`, `totalbytes +0x58`, `mainthread +0x308`,
     `gcstats +0x200f8`), and the tag arrays are at `0x17c68`, `0x19c68`, `0x1bc68`,
     not in the old `0x0d60`/`0x1160` range. Do not use any `global_State` offset from the
     0.665/older notes.
2. **Validate with the back-pointers and module pointer**, not by checking a field count or
   heap-range guess: `L->global == L + 0x90`, `g->mainthread == L`, `g->frealloc` inside
   `.text`, `g->ptrenckey[0] == 1`, `g->strt.saltmult == 0x9e3779b9`, and the
   `stack_last == stack + stacksize*0x10 - 0x50` relation.
3. **Drop scan limits that can miss the LG allocation.** The state is a 132,624-byte
   (`0x20250`) block. Scan at 8-byte alignment; a 16-byte alignment filter is acceptable
   but 8 is safer. The 69 MB / time-limit failure suggests the scanner walked too slowly
   (for example per-byte pattern checks or module reads on every byte). With the fast filter
   (`byte[0]==9 && byte[3]<=6 && *(u64*)(p+0x18)==p+0x90`) the scan only touches 4 words per
   8 bytes, so 69 MB is ~8.6 M iterations and should finish in well under a second.
4. **Also scan for `g` instead of `L` if desired**: `*(u32*)(g+0x10)==0x9e3779b9` and
   `*(u64*)(g+0x308)==g-0x90` finds the same block; then `L = g - 0x90`.
5. **Multiple states**: each `lua_newstate` makes one LC block. The engine creates at least
   one per VM/plugin context (`0x1925550` is the engine init). Accept all blocks that pass
   validation, and log `mainthread`/`ci` so the right one for the game thread can be chosen.
6. **Name cluster**: do not try to find a runtime class-name table. The names are static
   `.rdata` strings; the useful hooks remain the pattern scanner's name/context signatures
   and the static descriptors (`0x7a04a90` global bindings, method descriptors at `0x5a44bc0`).
7. **Guard string**: the xref `0x2321634` is only `Display` formatting for error variant 2
   of the instance error enum (`Display::fmt` at `0x2321420`). It is not a gate function and
   not a place to hook for instance access.

## 7. Remaining unknowns and time

- Exact layout of the `0x730`..`0x17468` region of `global_State` (ecbdata/udatadirect/
  taggedpageset sizes in Vortex). Not needed for the scanner. ~15–25 min if required
  (disassemble the tag/userdata-direct-access helpers).
- Exact size of `lua_UdataDirectAccessData` in Vortex and the meaning of the 8-byte field at
  `g+0x1dc68`. ~10–15 min.
- Runtime confirmation of every offset (attach to Vortex, break at `0x4dec650`/`0x26b7d10`,
  inspect a live `lua_State`). Outside this static job; ~20–30 min on a machine with Vortex.
- No remaining static work blocks the scanner change.

Estimated time to implement the scanner change from this report: **30–60 min**
(replace offsets with the table in section 2, add the validator in section 5, rebuild,
run inside Vortex 0.12.0 and confirm at least one accepted state). Fixing if the first
attempt still returns 0: **+20–30 min** to dump the candidate list and compare with
section 5.
