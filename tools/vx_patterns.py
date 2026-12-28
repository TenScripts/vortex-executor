#!/usr/bin/env python3
"""Test the Vortex 0.12.0 pattern table against a Vortex.exe image.

The scanner in src/dll/vx_patterns.cpp scans a loaded image over
[module_base, module_base + SizeOfImage).  This tool builds the same image from
the PE file (headers and sections at their virtual addresses), runs the
patterns from src/dll/vx_patterns.json, and checks that every pattern matches
exactly once at its expected RVA.  It also checks that the C++ table in
src/dll/vx_patterns.cpp agrees with the JSON table.

Usage:
  python tools/vx_patterns.py [--exe Vortex.exe] [--json path] [--allow-other-sha]

Exit status is 0 only when all patterns match uniquely at the expected RVAs.
"""

import argparse
import hashlib
import json
import re
import struct
import sys
from pathlib import Path


def read_json(path: Path):
    with path.open("r", encoding="utf-8") as f:
        return json.load(f)


def parse_cpp_table(path: Path):
    text = path.read_text(encoding="utf-8")
    rx = re.compile(
        r'\{"([^"]+)",\s*"([^"]+)",\s*0x([0-9a-fA-F]+)u,\s*"([^"]+)"'
    )
    rows = []
    for m in rx.finditer(text):
        rows.append({
            "id": m.group(1),
            "kind": m.group(2),
            "expected_rva": "0x" + m.group(3).lower(),
            "bytes": m.group(4),
        })
    return rows


def check_tables(json_doc, cpp_path: Path):
    if not cpp_path.exists():
        print(f"note: {cpp_path} not found, C++ table check skipped")
        return True
    cpp_rows = parse_cpp_table(cpp_path)
    json_rows = json_doc["patterns"]
    if len(cpp_rows) != len(json_rows):
        print(f"FAIL table count: JSON={len(json_rows)} C++={len(cpp_rows)}")
        return False
    ok = True
    for j, c in zip(json_rows, cpp_rows):
        if (j["id"], j["kind"], int(j["expected_rva"], 16), j["bytes"]) != (
            c["id"], c["kind"], int(c["expected_rva"], 16), c["bytes"]
        ):
            print(f"FAIL table mismatch for id={j['id']}")
            ok = False
    if ok:
        print(f"OK tables agree: {len(json_rows)} patterns")
    return ok


def build_image(data: bytes):
    if data[:2] != b"MZ":
        raise ValueError("missing MZ header")
    peoff = struct.unpack_from("<I", data, 0x3C)[0]
    if data[peoff:peoff + 4] != b"PE\0\0":
        raise ValueError("missing PE header")
    machine, nsec = struct.unpack_from("<HH", data, peoff + 4)
    optsize = struct.unpack_from("<H", data, peoff + 20)[0]
    if machine != 0x8664:
        raise ValueError("not an x64 PE")
    opt = peoff + 24
    if struct.unpack_from("<H", data, opt)[0] != 0x20B:
        raise ValueError("not PE32+")
    size_of_image = struct.unpack_from("<I", data, opt + 56)[0]
    size_of_headers = struct.unpack_from("<I", data, opt + 60)[0]
    image = bytearray(size_of_image)
    headers = min(size_of_headers, len(data), size_of_image)
    image[:headers] = data[:headers]
    sec = opt + optsize
    for i in range(nsec):
        sh = sec + i * 40
        vsize, va, rawsize, rawptr = struct.unpack_from("<IIII", data, sh + 8)
        if vsize == 0:
            vsize = rawsize
        if rawsize == 0 or va >= size_of_image:
            continue
        n = min(rawsize, vsize, size_of_image - va, max(0, len(data) - rawptr))
        if n > 0:
            image[va:va + n] = data[rawptr:rawptr + n]
    return bytes(image), size_of_image


def compile_pattern(pattern: str):
    toks = pattern.split()
    rx = bytearray()
    i = 0
    while i < len(toks):
        if toks[i] == "??":
            j = i
            while j < len(toks) and toks[j] == "??":
                j += 1
            rx += b".{%d}" % (j - i)
            i = j
        else:
            rx += re.escape(bytes([int(toks[i], 16)]))
            i += 1
    return re.compile(bytes(rx), re.S)


def main():
    root = Path(__file__).resolve().parent.parent
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--exe", default="Vortex.exe", help="path to Vortex.exe")
    ap.add_argument("--json", default=str(root / "src" / "dll" / "vx_patterns.json"))
    ap.add_argument("--cpp", default=str(root / "src" / "dll" / "vx_patterns.cpp"))
    ap.add_argument("--allow-other-sha", action="store_true",
                    help="run even if the file hash differs from the 0.12.0 table")
    args = ap.parse_args()

    doc = read_json(Path(args.json))
    ok = check_tables(doc, Path(args.cpp))

    exe = Path(args.exe)
    try:
        data = exe.read_bytes()
    except OSError as exc:
        print(f"FAIL: cannot read {exe}: {exc}")
        return 1
    sha = hashlib.sha256(data).hexdigest()
    expected_sha = doc.get("image_sha256", "")
    print(f"file={exe} size={len(data)} sha256={sha}")
    if expected_sha and sha != expected_sha:
        print(f"note: sha256 differs from the 0.12.0 table ({expected_sha})")
        if not args.allow_other_sha:
            print("FAIL: hash mismatch (pass --allow-other-sha to scan another build)")
            return 1

    try:
        image, image_size = build_image(data)
    except ValueError as exc:
        print(f"FAIL: {exc}")
        return 1
    print(f"image_size=0x{image_size:x}")

    total = len(doc["patterns"])
    unique = miss = ambig = wrong = 0
    for entry in doc["patterns"]:
        pid = entry["id"]
        expected = int(entry["expected_rva"], 16)
        rx = compile_pattern(entry["bytes"])
        hits = [m.start() for m in rx.finditer(image)]
        if len(hits) == 0:
            miss += 1
            print(f"PATTERN MISS id={pid} kind={entry['kind']} expected_rva=0x{expected:x} matches=0")
        elif len(hits) > 1:
            ambig += 1
            print(f"PATTERN AMBIG id={pid} kind={entry['kind']} expected_rva=0x{expected:x} "
                  f"matches={len(hits)} first_rva=0x{hits[0]:x}")
        elif hits[0] != expected:
            wrong += 1
            print(f"PATTERN RVA_MISMATCH id={pid} kind={entry['kind']} expected_rva=0x{expected:x} "
                  f"match_rva=0x{hits[0]:x} matches=1")
        else:
            unique += 1
            print(f"PATTERN OK id={pid} kind={entry['kind']} expected_rva=0x{expected:x} "
                  f"match_rva=0x{hits[0]:x} matches=1")

    print(f"patterns_scanned={total} unique={unique} miss={miss} ambiguous={ambig} wrong_rva={wrong}")
    if unique == total and miss == 0 and ambig == 0 and wrong == 0 and ok:
        print(f"PASS {total}/{total} unique matches at expected RVAs")
        return 0
    print("FAIL pattern check")
    return 1


if __name__ == "__main__":
    sys.exit(main())
