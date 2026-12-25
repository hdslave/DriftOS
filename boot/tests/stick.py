"""Made-up programs, plug-ins and sticks for the launcher's tests."""
import io
import re
import struct
import subprocess
import tempfile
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


def kernel(version="6.12.1"):
    """What programs on Linux 6.12 share in kernel/: each file with its .sha256 beside it, as sha256sum writes it."""
    files = {"zImage-sp16-dtb": b"Linux " + version.encode() * 700, "kexec_ram.ko": b"\x7fELF module " + version.encode() * 300}
    return {"kernel/" + name: content for name, content in files.items()} | {
        f"kernel/{name}.sha256": f"{sha256(content).hexdigest()}  {name}\n".encode() for name, content in files.items()}


class Fat:
    """A FAT32 stick in a file. A copy of the file while it is mounted is what a pulled stick has on it. Needs root."""
    MEGABYTES = 36  # with the smallest clusters there are, the least that is FAT32

    def __init__(self, image, folder):
        self.image, self.folder = Path(image), Path(folder)

    def format(self):
        with open(self.image, "wb") as f:
            f.truncate(self.MEGABYTES << 20)
        subprocess.run(["mkfs.vfat", "-F", "32", "-s", "1", str(self.image)], check=True, capture_output=True)
        return self

    def mount(self, how="rw"):
        self.folder.mkdir(exist_ok=True)
        subprocess.run(["mount", "-t", "vfat", "-o", f"loop,utf8=1,{how}", str(self.image), str(self.folder)], check=True, capture_output=True)
        return self

    def unmount(self):
        subprocess.run(["umount", str(self.folder)], check=True, capture_output=True)

    def copy(self, image):
        subprocess.run(["cp", "--sparse=always", str(self.image), str(image)], check=True)
        return Fat(image, self.folder)

    def damage(self, content):
        """The file with this content loses its second cluster: the stick has a real error. Not while it is mounted."""
        with open(self.image, "r+b") as f:
            image = f.read()
            reserved, tables, sectors = (int.from_bytes(image[at:at + size], "little") for at, size in ((14, 2), (16, 1), (36, 4)))
            data = (reserved + tables * sectors) * 512
            for found in re.finditer(re.escape(content), image[data:]):  # what was deleted is still there, but its cluster is free
                entry = reserved * 512 + (found.start() // 512 + 2) * 4
                if any(image[entry:entry + 4]):
                    for table in range(tables):
                        f.seek(entry + table * sectors * 512)
                        f.write(b"\0\0\0\0")
                    return
        raise AssertionError("no file has this content")

    def half_rename(self, new, old):
        """A cut in the middle of a rename in the top folder: `new` has the file of `old`, and `old` is still there. They are
        given as their short names on the drive, "NAME    EXT". Not while it is mounted."""
        with open(self.image, "r+b") as f:
            image = f.read()
            to, of = (image.index(name.encode()) for name in (new, old))
            for at, size in ((20, 2), (26, 6)):  # where the file begins, and its size
                f.seek(to + at)
                f.write(image[of + at:of + at + size])

    def repair(self):
        subprocess.run(["fsck.vfat", "-a", str(self.image)], capture_output=True, check=False)

    def faults(self):
        """What a repair would find, except space that belongs to nobody, the rest of a long name that is gone, and the mark of
        a stick that was not ejected."""
        said = subprocess.run(["fsck.vfat", "-n", str(self.image)], capture_output=True, text=True, check=False).stdout
        harmless = ("fsck.fat", "Dirty bit", " Automatically removing", "Free cluster summary", "Reclaimed", "Leaving filesystem",
                    "There are differences", "Long filename fragment", "  (Maybe the start bit is missing", "This is mostly harmless", "  0x41", "  65:", "  Auto-", "  Not auto", str(self.image))
        return [line for line in said.splitlines() if line.strip() and not line.startswith(harmless)]

    @staticmethod
    def why_not():
        """Why this machine cannot have such a stick, or "" when it can."""
        with tempfile.TemporaryDirectory() as folder:
            try:
                Fat(f"{folder}/image", f"{folder}/stick").format().mount().unmount()
            except (OSError, subprocess.CalledProcessError) as error:
                return f"no FAT32 image can be mounted here: {error}"
        return ""
