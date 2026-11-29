#!/usr/bin/env python3
"""tools/gen/gen_app_info.py --check reads the app-info note as the boot menu does (src/apps.c elf_appinfo): the icon
at the descriptor's header length, a header of 128 bytes or more. The FRM1 flag at +128 of a 132-byte header says the
app creates the BOOTMENU_FRAME_READY receipt (tools/launch-transition/README.md); a 128-byte note is still a valid
note without it. The programs here are hand-made 32-bit little-endian ELF files with one PT_NOTE segment."""
import os
import pathlib
import struct
import subprocess
import sys
import tempfile

root = pathlib.Path(os.environ.get("APP_SOURCE_DIR", pathlib.Path(__file__).resolve().parents[3]))
gen = root / "tools" / "gen" / "gen_app_info.py"
SIZE = 16


def descriptor(header: int, flag: bytes) -> bytes:
    d = b"AINF" + struct.pack("<HH", 1, header)
    d += b"Test".ljust(48, b"\0") + b"1.0".ljust(24, b"\0") + b"org.example.test".ljust(40, b"\0")
    d += struct.pack("<HHI", SIZE, SIZE, 1)
    d += flag.ljust(header - 128, b"\0")
    return d + bytes(SIZE * SIZE * 4)


def program(desc: bytes) -> bytes:
    note = struct.pack("<III", 8, len(desc), 1) + b"APPINFO\0" + desc
    note += bytes(-len(note) % 4)
    ident = b"\x7fELF" + bytes([1, 1, 1]) + bytes(9)  # ELFCLASS32, little-endian, version 1
    elf = ident + struct.pack("<HHIIIIIHHHHHH", 2, 40, 1, 0, 52, 0, 0, 52, 32, 1, 0, 0, 0)
    elf += struct.pack("<IIIIIIII", 4, 84, 0, 0, len(note), len(note), 4, 4)  # PT_NOTE at offset 52 + 32
    return elf + note


def check(desc: bytes) -> subprocess.CompletedProcess:
    with tempfile.TemporaryDirectory() as d:
        exe = pathlib.Path(d) / "app"
        exe.write_bytes(program(desc))
        return subprocess.run([sys.executable, str(gen), "--check", str(exe)], capture_output=True, text=True)


failures = []
cases = [
    ("132-byte header with FRM1", descriptor(132, b"FRM1"), 0, ", first-frame receipt"),
    ("128-byte header (no flag)", descriptor(128, b""), 0, ""),
    ("132-byte header without FRM1", descriptor(132, b"NONE"), 0, ""),
    ("header shorter than 128 bytes", descriptor(132, b"FRM1")[:6] + struct.pack("<H", 124)
     + descriptor(132, b"FRM1")[8:], 1, None),
]
for name, desc, code, suffix in cases:
    r = check(desc)
    expected = f"app-info: Test 1.0 (org.example.test), icon {SIZE} x {SIZE}{suffix}" if suffix is not None else None
    first = (r.stdout.splitlines() or [""])[0].strip()  # the name line; the icon's hash follows it
    if r.returncode != code or (expected is not None and first != expected):
        failures.append(f"{name}: exit {r.returncode}, {r.stdout.strip() or r.stderr.strip()}")

for f in failures:
    print("FAIL", f)
print("gen_app_info --check:", "ok" if not failures else f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
