# Property dispatch candidates (Vortex 0.12.0)

Static analysis of `Vortex.exe` (image base `0x140000000`, `.text` RVA `0x1000`..`0x5351520`).
No game was run. All addresses are RVAs from the image base.

## Method

Searched `.text` for the type-code dispatcher shape used by the instance-access guard:

```
mov rax, [rcx]          ; type code = first dword of instance
lea r8, [rip + disp]    ; jump table base
movsxd rax, [r8 + rax*4]
add rax, r8
jmp rax
```

This pattern was found 14 times. Each jump table holds 256 `int32` offsets (1024 bytes) in `.rdata`.
For every hit the containing function was resolved via `.pdata`, and all `lea` targets inside that function were checked for printable ASCII strings (to identify the trait/role).

## Candidates (in address order)

| # | Dispatcher RVA | Jump table RVA | Function size | Distinct targets | Property-related? | Strings (sample) |
|---|---|---|---|---|---|---|
| 1 | `0x00c7907` | `0x5425350` | `0xa9` | 89 | No | (none printable) |
| 2 | `0x1293660` | `0x545d140` | `0x1d4` | 128 | No | `Lost`/`Outdated`/`Timeout`/`Occluded`, `SuboptimalDuplicateRegistration...` |
| 3 | `0x1899440` | `0x546cff4` | `0x18e` | 79 | No | `InvalidOffset`/`WebCanvasWindowHandle`/... (web canvas) |
| 4 | `0x19f9d50` | `0x5471970` | n/a (inlined) | 105 | No | (not a function start) |
| 5 | `0x1aa6e24` | `0x5473030` | `0x176` | 188 | No | `Castable formats require at least Device12` (graphics) |
| 6 | `0x1ccd256` | `0x547dc70` | `0x1cf` | 222 | No | `ColumnTooLarge`/`InvalidCharBoundary`/... (text) |
| 7 | `0x1e5b064` | `0x54881f0` | `0xb2` | 180 | No | (none printable) |
| 8 | `0x2039070` | `0x548ffd0` | n/a (inlined) | 87 | No | (not a function start) |
| 9 | `0x21f8e1b` | `0x549a148` | `0x3a1` | 156 | No | `UnsupportedCrl...` (crypto/x509) |
| 10 | `0x2321420` | `0x54a1640` | `0x67c` | 142 | **Yes** | `no property has that name`, `the value is too large to replicate` |
| 11 | `0x2ad70ab` | `0x54b5340` | `0x18d` | 146 | No | `InvalidOffset`/`WebCanvasWindowHandle`/... (web canvas) |
| 12 | `0x328e724` | `0x54c7e40` | `0x370` | 125 | No | (none printable) |
| 13 | `0x34222c4` | `0x54cb520` | `0xa6` | 111 | No | (none printable) |
| 14 | `0x3c587d3` | `0x54e3fdc` | `0x155` | 222 | No | (none printable) |

## Key findings

- Only candidate 10 (`0x2321420`) references property-related strings. It is the instance-access guard already hooked. Per task instructions this address is abandoned (it showed `total=0` in two live rounds).
- The other 13 dispatchers are not property-related (their strings point to graphics, crypto, web-canvas, text, etc.). They are distinct enums, not instance property dispatch.
- `0x2321420` is called from 235 sites across 231 distinct functions (1-2 calls each). No single dominant caller; it is a low-level validation gate, not a unique property entry point.
- A property getter wrapper was found at RVA `0x2329030` (calls the guard with `rcx=instance`, `rdx=property descriptor`; on success writes the value into the caller's struct). Its setter counterpart was not located.

## Conclusion

No distinct second candidate could be pinned statically. The property read/write path either goes through the guard (`0x2321420`) via code paths not exercised in the test world, or uses Bevy reflection (vtable dispatch) which the global jump-table scan cannot find.

## What would settle it

A runtime dump from a live round that captures, for a property read or write:
- the function RVA (caller stacks) where the instance pointer is in `rcx` and a property id/name pointer is in `rdx`/`r8`,
- the bytes at that function's entry (to confirm the calling convention),
- the instance's type code (first dword) and the property value before/after.

That dump would identify the real entry point without guessing. Until then no second hook address is added.
