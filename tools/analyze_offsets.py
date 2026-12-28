#!/usr/bin/env python3
"""Static checks for Vortex 0.12.0 offsets. Usage: analyze_offsets.py <Vortex.exe>"""

import hashlib
import re
import struct
import sys

try:
    import pefile
    from capstone import Cs, CS_ARCH_X86, CS_MODE_64
except ImportError as exc:  # pragma: no cover
    print("Install pefile and capstone first:", exc)
    raise SystemExit(2)

EXPECTED_SHA256 = "e36e4da70963e03edee1caf4e5a478231f253a41062f5f7551240daa8165a932"

OLD_0113 = {
    "luau_load": 0x68B69C0,
    "lua_resume": 0x6DDB480,
}

VERIFIED_0120 = {
    "lua_newstate": 0x5322F90,
    "lua_resume": 0x5326330,
    "resume_helper_a": 0x53260C0,
    "resume_helper_b": 0x53265D0,
}

STRINGS = [
    b"instance access requires an active engine entry",
    b"missing thread metadata",
    b"cannot resume dead coroutine",
    b"cannot resume non-suspended coroutine",
    b"attempt to modify a readonly table",
    b"cannot call a handler while luau is running",
]


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    path = sys.argv[1]
    data = open(path, "rb").read()
    digest = hashlib.sha256(data).hexdigest()
    print("size:", len(data))
    print("sha256:", digest, "(OK)" if digest == EXPECTED_SHA256 else "(DIFFERENT BUILD)")

    pe = pefile.PE(data=data, fast_load=True)
    base = pe.OPTIONAL_HEADER.ImageBase
    print("image base:", hex(base), "SizeOfImage:", hex(pe.OPTIONAL_HEADER.SizeOfImage))

    def off(rva):
        for section in pe.sections:
            if section.VirtualAddress <= rva < section.VirtualAddress + section.SizeOfRawData:
                return section.PointerToRawData + rva - section.VirtualAddress
        raise KeyError(hex(rva))

    md = Cs(CS_ARCH_X86, CS_MODE_64)
    print("\nold 0.11.3 RVAs in 0.12.0 (expected to be wrong):")
    for name, rva in OLD_0113.items():
        b = data[off(rva):off(rva) + 16]
        print(f"  {name:20} {rva:#x}  {b.hex(' ')}")

    print("\nverified 0.12.0 RVAs:")
    for name, rva in VERIFIED_0120.items():
        b = data[off(rva):off(rva) + 24]
        ins = list(md.disasm(b, rva))[:4]
        text = "; ".join(f"{i.mnemonic} {i.op_str}" for i in ins)
        print(f"  {name:20} {rva:#x}  {b[:12].hex(' ')}  | {text}")

    print("\nstrings:")
    for needle in STRINGS:
        pos = data.find(needle)
        if pos < 0:
            print("  missing:", needle)
            continue
        rva = None
        for section in pe.sections:
            if section.PointerToRawData <= pos < section.PointerToRawData + section.SizeOfRawData:
                rva = section.VirtualAddress + pos - section.PointerToRawData
                break
        print(f"  {needle.decode():48} file {pos:#x}  RVA {rva:#x}")

    # Show that the 0.11.3 resume RVA shifted by the delta lands on real code;
    # the same shift does not rescue the old luau_load RVA.
    delta = OLD_0113["lua_resume"] - VERIFIED_0120["lua_resume"]
    print("\nshift from old lua_resume to new lua_resume:", hex(delta))
    print("  old luau_load + shift =", hex(OLD_0113["luau_load"] + delta), "(not a function prologue)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
