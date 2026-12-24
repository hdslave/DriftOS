"""Made-up programs, plug-ins and sticks for the launcher's tests."""
import io
import struct
import zipfile
from hashlib import sha256
from pathlib import Path

ICON = 32


def note(name, version, app_id, receipt=True, colour=(42, 212, 165)):
    """The app-info note that tools/gen/gen_app_info.py gives a program."""
    desc = b"AINF" + struct.pack("<HH", 1, 132) + name.encode().ljust(48, b"\0") + version.encode().ljust(24, b"\0")
    desc += app_id.encode().ljust(40, b"\0") + struct.pack("<HHI", ICON, ICON, 1) + (b"FRM1" if receipt else b"\0" * 4)
    for y in range(ICON):
        for x in range(ICON):
            edge = min(x, y, ICON - 1 - x, ICON - 1 - y) < 3
            desc += bytes((*colour, 255)) if not edge else bytes((20, 24, 30, 255))
    return struct.pack("<III", 8, len(desc), 1) + b"APPINFO\0" + desc


def elf(kind=3, interpreter=True, notes=b"", body=b"", hard_float=False):
    """A 32-bit ARM ELF file: kind 2 is an executable, 3 a shared object. The section table is last, as linkers do it."""
    parts = []
    if interpreter:
        parts.append((3, b"/lib/ld-linux.so.3\0\0"))
    if notes:
        parts.append((4, notes))
    at = 52 + 32 * len(parts)
    headers = data = b""
    for type_, content in parts:
        headers += struct.pack("<8I", type_, at + len(data), 0, 0, len(content), len(content), 4, 4)
        data += content.ljust((len(content) + 3) // 4 * 4, b"\0")
    data += body.ljust((len(body) + 3) // 4 * 4, b"\0")
    names = b"\0.shstrtab\0\0"
    sections = at + len(data) + len(names)
    head = b"\x7fELF\1\1\1" + b"\0" * 9 + struct.pack("<HHIIIIIHHHHHH", kind, 40, 1, 0, 52, sections,
                                                      0x05000400 if hard_float else 0x05000200, 52, 32, len(parts), 40, 2, 1)
    table = b"\0" * 40 + struct.pack("<10I", 1, 3, 0, 0, at + len(data), len(names), 0, 0, 1, 0)
    return head + headers + data + names + table


def program(name="DriftOS", version="0.0.8", app_id="io.github.hdslave.driftos", receipt=True, body=b"", colour=(42, 212, 165)):
    return elf(notes=note(name, version, app_id, receipt, colour), body=body)


def plugin(body=b"plug-in"):
    return elf(interpreter=False, body=body)


def write(path, content):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(content if isinstance(content, bytes) else content.encode())


def as_bytes(files):
    return {name: content if isinstance(content, bytes) else content.encode() for name, content in files.items()}


def package(files, type_="app", id_="driftos", name="DriftOS", version="0.0.8", launcher="", old=()):
    """A release's files with their list, package.txt (docs/release-zip.md). old: {plug-in's file: [(name then, content then)]}"""
    files, old = as_bytes(files), dict(old)
    text = f"type={type_}\nid={id_}\nname={name}\nversion={version}\n" + (f"launcher={launcher}\n" if launcher else "") + "\n"
    for path, content in sorted(files.items()):
        text += f"file {sha256(content).hexdigest()} {len(content)} {path}\n"
        for before, was in old.get(path, ()):
            text += f"old {sha256(was).hexdigest()} plugins/{before}\n"
    return {"package.txt": (text + "end\n").encode(), **files}


def zipped(files, method=zipfile.ZIP_DEFLATED):
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w", method) as z:
        for name, content in as_bytes(files).items():
            z.writestr(name, content)
    return out.getvalue()


def put(folder, files):
    """The files as they are after unpacking."""
    for name, content in files.items():
        write(Path(folder) / name, content)


def tree(stick):
    """Every file of the stick with its content."""
    return {str(p.relative_to(stick)): p.read_bytes() for p in sorted(Path(stick).rglob("*")) if p.is_file()}
