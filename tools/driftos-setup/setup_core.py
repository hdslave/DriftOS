"""Conservative file-level installer. No formatting, recursive deletes or shell commands."""
from __future__ import annotations

import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import stat
import ssl
import struct
import tempfile
import uuid
import zipfile
from dataclasses import dataclass
from contextlib import contextmanager
from typing import NamedTuple
from urllib.request import Request, urlopen

META = ".driftos-setup"
MIDI = "driftos-data/driftos/MIDI/presets.tsv"
CHORD_BANK = "driftos-data/driftos/Chords/MIDI.tsv"
RETIRED = "driftos-data/driftos-docs/RETIRED.tsv"
REPO = "hdslave/DriftOS"
MAX_BYTES = 200 * 1024 * 1024
VERSION = re.compile(r"v[0-9]+\.[0-9]+\.[0-9]+(?:-[A-Za-z0-9.-]+)?\Z")
HASH = re.compile(r"[0-9a-f]{64}\Z")
# build.py puts one stick ZIP and its checksum here. A run from source has no such folder.
INCLUDED = Path(__file__).resolve().parent / "included"
RESERVED = re.compile(r"(?:CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(?:\..*)?\Z", re.I)


class Refused(Exception):
    """An unsafe or unsupported operation; leave the user's library alone."""


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def safe_parts(name: str) -> tuple[str, ...]:
    parts = tuple(name.split("/"))
    if any(not p or p in (".", "..") or p.endswith((" ", ".")) or RESERVED.fullmatch(p)
           or len(p) > 240 or any(c in '\\:*?"<>|' or ord(c) < 32 or ord(c) == 127 for c in p)
           for p in parts):
        raise Refused(f"Unsafe path: {name!r}")
    return parts


def allowed(name: str) -> bool:
    p = safe_parts(name)
    return (name in ("driftos", "autoexec.bin", MIDI, CHORD_BANK)
            or len(p) >= 3 and p[:2] == ("driftos-data", "driftos-docs")
            or len(p) >= 2 and p[0] == "Plugins" and not any(x.startswith(".") for x in p[1:])
            or len(p) >= 3 and p[0] == "PluginDocs" and p[1].endswith("-docs"))


def checksum_for(checksums: bytes, filename: str) -> str:
    matches = []
    for line in checksums.decode("ascii").splitlines():
        match = re.fullmatch(r"([0-9a-f]{64}) [ *](.+)", line)
        if match and match[2] == filename:
            matches.append(match[1])
    if len(matches) != 1:
        raise Refused("The release checksum does not identify exactly one stick ZIP.")
    return matches[0]


@dataclass(frozen=True)
class Package:
    version: str
    files: dict[str, bytes]
    digest: str

    @classmethod
    def read(cls, archive: bytes, checksums: bytes, filename: str):
        m = re.fullmatch(r"driftos-([0-9]+\.[0-9]+\.[0-9]+(?:-[A-Za-z0-9.-]+)?)-stick\.zip", filename)
        if not m or len(archive) > MAX_BYTES or sha(archive) != checksum_for(checksums, filename):
            raise Refused("Download checksum or package name is invalid.")
        files = {}
        seen = {}
        with zipfile.ZipFile(io.BytesIO(archive)) as z:
            if sum(i.file_size for i in z.infolist()) > MAX_BYTES or len(z.infolist()) > 4096:
                raise Refused("Package is too large.")
            for info in z.infolist():
                name = info.orig_filename
                if info.is_dir():
                    raise Refused("Expected a file-only DriftOS stick package.")
                parts = safe_parts(name)
                kind = stat.S_IFMT(info.external_attr >> 16) if info.create_system == 3 else 0
                if kind not in (0, stat.S_IFREG) or not allowed(name):
                    raise Refused(f"Unexpected package entry: {name}")
                for n in range(1, len(parts) + 1):
                    prefix = "/".join(parts[:n])
                    key = prefix.casefold()
                    folder = n < len(parts)
                    if key in seen and (not folder or seen[key] != (prefix, True)):
                        raise Refused(f"Duplicate or conflicting entry: {name}")
                    seen[key] = (prefix, folder)
                files[name] = z.read(info)
        if not {"driftos", "autoexec.bin", MIDI}.issubset(files):
            raise Refused("Incomplete DriftOS stick package.")
        # Check the intended executable architecture, not just the filename.
        elf = files["driftos"]
        if len(elf) < 52 or elf[:6] != b"\x7fELF\x01\x01" or elf[18:20] != b"\x28\x00":
            raise Refused("The sampler is not a 32-bit ARM executable.")
        if not files["autoexec.bin"] or len(files["autoexec.bin"]) % 512:
            raise Refused("The boot menu image is invalid.")
        return cls(m[1], files, sha(archive))


def package_in(folder: Path) -> Package | None:
    """Read the one stick ZIP in a folder through the same checks as a download."""
    archives = sorted(folder.glob("driftos-*-stick.zip"))
    if not archives:
        return None
    if len(archives) != 1:
        raise Refused("Expected one DriftOS stick ZIP.")
    archive = archives[0]
    checksums = archive.with_name(archive.name.removesuffix("-stick.zip") + ".sha256")
    return Package.read(archive.read_bytes(), checksums.read_bytes(), archive.name)


def included() -> Package | None:
    """The stick package built into this copy of Setup, which needs no internet connection."""
    return package_in(INCLUDED)


def version_key(version: str):
    """Order versions as Semantic Versioning does: a preview comes before its final release."""
    number, _, preview = version.removeprefix("v").partition("-")
    return (tuple(int(n) for n in number.split(".")), not preview,
            [(not p.isdigit(), int(p) if p.isdigit() else 0, p) for p in preview.split(".")])


def older(version: str, installed: str | None) -> bool:
    return installed is not None and version_key(version) < version_key(installed)


def program_version(path: Path) -> str | None:
    """The version a DriftOS program shows in the boot menu, read from its app-info note (tools/gen/gen_app_info.py).
    None for a program without one, such as another application or a damaged file."""
    try:
        with path.open("rb") as f:
            def read(at, size):
                f.seek(at)
                data = f.read(size)
                if len(data) != size:
                    raise ValueError("The program ends early.")
                return data
            elf = read(0, 52)
            if elf[:6] != b"\x7fELF\x01\x01":
                return None
            headers, = struct.unpack_from("<I", elf, 28)
            size, count = struct.unpack_from("<HH", elf, 42)
            left = 64  # notes to look at; a real build has two
            for i in range(min(count, 32)):
                kind, at, _, _, length = struct.unpack("<5I", read(headers + i * size, 20))
                end = at + length
                while kind == 4 and at + 12 <= end and left:  # PT_NOTE: one note after another
                    left -= 1
                    name, body, note = struct.unpack("<3I", read(at, 12))
                    at += 12 + ((name + 3) & ~3)
                    if (name, note) == (8, 1) and body >= 128 and read(at - 8, 8) == b"APPINFO\0":
                        info = read(at, 128)
                        version = info[56:80].split(b"\0")[0].decode("ascii")
                        known = info[:6] == b"AINF\x01\0" and VERSION.fullmatch("v" + version)
                        return version if known else None
                    at += (body + 3) & ~3
    except (OSError, ValueError, struct.error):
        pass
    return None


def fetch(url, limit, timeout=60):
    req = Request(url, headers={"User-Agent": "DriftOS-Setup/1", "Accept": "application/json"})
    # Frozen desktop builds ship current trusted CA roots; never disable TLS.
    try:
        import certifi
    except ImportError:
        context = ssl.create_default_context()
    else:
        context = ssl.create_default_context(cafile=certifi.where())
    with urlopen(req, timeout=timeout, context=context) as r:
        data = r.read(limit + 1)
    if len(data) > limit:
        raise Refused("Download exceeded its size limit.")
    return data


def releases(have: Package | None = None):
    """Published versions, newest first. Leaves out the one whose stick ZIP is identical to `have`."""
    data = json.loads(fetch(f"https://api.github.com/repos/{REPO}/releases?per_page=30", 4_000_000,
                            timeout=15 if have else 60))
    result = []
    for release in data:
        tag = release.get("tag_name", "")
        if release.get("draft") or not VERSION.fullmatch(tag):
            continue
        digests = {a["name"]: a.get("digest") for a in release.get("assets", [])}
        stem = "driftos-" + tag[1:]
        archive = stem + "-stick.zip"
        if not {archive, stem + ".sha256"} <= digests.keys():
            continue
        if have and tag == "v" + have.version and digests[archive] == "sha256:" + have.digest:
            continue
        result.append(tag)
    return result


def latest(tags: list[str]) -> str:
    """The version to offer from releases(): the newest, unless a final release has a higher number."""
    return max([tags[0], *(t for t in tags if "-" not in t)], key=version_key)


def download(tag):
    if not VERSION.fullmatch(tag):
        raise Refused("Invalid version.")
    stem = "driftos-" + tag[1:]
    name = stem + "-stick.zip"
    base = f"https://github.com/{REPO}/releases/download/{tag}/"
    checksums = fetch(base + stem + ".sha256", 100_000)
    return Package.read(fetch(base + name, MAX_BYTES), checksums, name)


def is_link(p: Path) -> bool:
    s = p.lstat()
    return stat.S_ISLNK(s.st_mode) or bool(getattr(s, "st_file_attributes", 0) & 0x400)


def target(root: Path, name: str) -> Path:
    """Reject aliases, links, reparse points and unexpected case on case-sensitive hosts."""
    if not root.is_dir() or is_link(root):
        raise Refused("The selected drive is not available.")
    p = root
    parts = safe_parts(name)
    for i, part in enumerate(parts):
        if p.exists():
            if is_link(p) or not p.is_dir():
                raise Refused(f"Not a real directory: {p}")
            aliases = [x.name for x in p.iterdir() if x.name.casefold() == part.casefold()]
            if aliases and aliases != [part]:
                raise Refused(f"Conflicting filename (case): {p / part}")
        p = p / part
        if p.exists() or p.is_symlink():
            if is_link(p) or (i < len(parts)-1 and not p.is_dir()):
                raise Refused(f"Unsafe file or directory: {p}")
    return p


def file_hash(p: Path):
    if not p.exists():
        return None
    if is_link(p) or not p.is_file():
        raise Refused(f"Not a regular file: {p}")
    with p.open("rb") as f:
        h = hashlib.sha256()
        for block in iter(lambda: f.read(1024 * 1024), b""):
            h.update(block)
        return h.hexdigest()


def old_file_hash(root, name):
    """The hash of a file that a package replaces under another name, or None if there is no such file.
    A folder, a link or another spelling of the name is not the released file: ""."""
    try:
        return file_hash(target(root, name))
    except Refused:
        return ""


def flush_dir(p: Path):
    # Directory fsync is not available on every FAT/Windows implementation.
    if os.name != "nt":
        try:
            fd = os.open(p, os.O_RDONLY)
            try:
                os.fsync(fd)
            finally:
                os.close(fd)
        except OSError:
            pass


def write_file(p: Path, data: bytes, expected):
    p.parent.mkdir(parents=True, exist_ok=True)
    if file_hash(p) != expected:
        raise Refused(f"File changed since review: {p.name}")
    fd, temp = tempfile.mkstemp(prefix=".driftos-temp-", dir=p.parent)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        if file_hash(p) != expected:
            raise Refused(f"File changed during copy: {p.name}")
        os.replace(temp, p)
        flush_dir(p.parent)
        if file_hash(p) != sha(data):
            raise Refused(f"Verification failed: {p.name}")
    finally:
        if os.path.exists(temp):
            os.unlink(temp)


def encode(obj):
    return (json.dumps(obj, indent=2, sort_keys=True) + "\n").encode()


def read_json(p):
    if not p.exists():
        return None
    if is_link(p) or not p.is_file() or p.stat().st_size > 2_000_000:
        raise Refused("Invalid installer receipt or recovery journal.")
    return json.loads(p.read_bytes())


def receipt(root):
    r = read_json(target(root, META + "/receipt.json")) or {"files": {}}
    if not isinstance(r, dict) or not isinstance(r.get("files"), dict):
        raise Refused("Invalid installer receipt.")
    for name, digest in r["files"].items():
        if not allowed(name) or not isinstance(digest, str) or not HASH.fullmatch(digest):
            raise Refused("Invalid installer receipt.")
    return r


@contextmanager
def exclusive(root, check):
    """OS-backed lock released on crash, unlike a stale marker file."""
    check()
    lock = target(root, META + "/operation.lock")
    lock.parent.mkdir(parents=True, exist_ok=True)
    if lock.exists() and (is_link(lock) or not lock.is_file()):
        raise Refused("Unsafe operation lock.")
    with lock.open("a+b") as f:
        if f.seek(0, os.SEEK_END) == 0:
            f.write(b"0")
            f.flush()
        f.seek(0)
        try:
            if os.name == "nt":
                import msvcrt
                msvcrt.locking(f.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as e:
            raise Refused("Another installer is using this stick.") from e
        try:
            check()
            yield
        finally:
            if os.name == "nt":
                f.seek(0)
                msvcrt.locking(f.fileno(), msvcrt.LK_UNLCK, 1)
            else:
                fcntl.flock(f, fcntl.LOCK_UN)


@dataclass(frozen=True)
class Plan:
    version: str
    digest: str
    before: dict
    changes: list[dict]  # new files and replacements first, then removals ("new" is None)
    keep: list[str]
    same: list[str]
    conflicts: list[str]
    replaced_by: dict[str, str]  # each old file of a renamed release on the stick, and its new name
    superseded: list[str]  # those of them that are kept
    installed: str | None = None  # the version of the DriftOS program on the stick, when it can be read

    @property
    def downgrade(self) -> bool:
        return older(self.version, self.installed)

    @property
    def other_build(self) -> bool:
        """The stick has this version number with a different program, so which one is newer is unknown."""
        return self.version == self.installed and any(c["name"] == "driftos" for c in self.changes)


def legacy_hashes(root):
    """Existing release docs record boot menu/plug-in hashes. Only an exact
    digest match permits automatic replacement of an older bundle."""
    result = {}
    for doc in ("BOOTMENU.txt", "PLUGINS.txt"):
        path = target(root, "driftos-data/driftos-docs/" + doc)
        if not path.exists():
            continue
        if not path.is_file() or path.stat().st_size > 100_000:
            continue
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            m = re.fullmatch(r"(autoexec\.bin|Plugins/[^\r\n]+)  SHA-256 ([0-9a-f]{64})", line)
            if m and allowed(m[1]) and (m[1] == "autoexec.bin" or m[1].endswith(".clap")):
                if m[1] in result and result[m[1]] != m[2]:
                    raise Refused("Conflicting previous bundle hashes; review the stick manually.")
                result[m[1]] = m[2]
    return result


def retired_files(package):
    """The package's list of replaced files: each old path, its replacement and the released hashes of the old file."""
    result = {}
    for line in package.files.get(RETIRED, b"").decode("utf-8", errors="replace").splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split("\t")
        if len(fields) != 4:
            raise Refused("Invalid list of replaced files in the package.")
        old, new, _, digest = fields
        # Only plug-ins and their documents. Presets, samples and the user's library can never be listed.
        folder = safe_parts(old)[0]
        if (folder not in ("Plugins", "PluginDocs") or folder != safe_parts(new)[0] or not allowed(old)
                or not allowed(new) or old.casefold() == new.casefold() or not HASH.fullmatch(digest)
                or result.setdefault(old, (new, set()))[0] != new):
            raise Refused("Invalid list of replaced files in the package.")
        result[old][1].add(digest)
    return result


def plan(root: Path, package: Package, replace_untracked=False, bootmenu=False):
    if target(root, META + "/pending.json").exists():
        raise Refused("An interrupted update needs recovery first.")
    before = receipt(root)
    managed = dict(legacy_hashes(root))
    managed.update(before["files"])
    changes, keep, same, conflicts = [], [], [], []
    for name, data in sorted(package.files.items()):
        old = file_hash(target(root, name))
        new = sha(data)
        if old == new:
            same.append(name)
        elif old is None:
            changes.append({"name": name, "old": None, "new": new})
        elif name == MIDI:
            keep.append(name)
        elif name == "driftos" or old == managed.get(name) or (name == "autoexec.bin" and bootmenu):
            changes.append({"name": name, "old": old, "new": new})
        elif name == "autoexec.bin":
            keep.append(name)
        elif replace_untracked:
            changes.append({"name": name, "old": old, "new": new})
        else:
            conflicts.append(name)
    installed = {*same, *(c["name"] for c in changes)}
    replaced_by, superseded = {}, []
    for name, (new, released) in sorted(retired_files(package).items()):
        if name in package.files or new not in package.files:
            continue
        old = old_file_hash(root, name)
        if old is None:
            continue
        replaced_by[name] = new
        if new in installed and (old in released or old == managed.get(name)):
            changes.append({"name": name, "old": old, "new": None})
        else:
            superseded.append(name)
    return Plan(package.version, package.digest, before, changes, keep, same, conflicts, replaced_by, superseded,
                program_version(target(root, "driftos")))


def remove_empty_folders(root, name):
    """Remove the documentation folder of a removed file once nothing is left in it. rmdir refuses anything else."""
    for folder in PurePosixPath(name).parents:
        if len(folder.parts) < 2:  # Plugins/ and PluginDocs/ stay.
            break
        try:
            p = target(root, str(folder))
            p.rmdir()
        except (OSError, Refused):
            break
        flush_dir(p.parent)


def remove_old_file(root, name, reviewed):
    """Remove an old file, and its documentation folder once that is empty. Returns False if the file stays, because
    it changed since the review or the computer does not delete it. Whether the drive is still there is for the caller
    to check."""
    p = root / name
    try:
        live = old_file_hash(root, name)
        if live not in (reviewed, None):
            return False
        if live is not None:
            p.unlink()
    except OSError:
        if os.path.lexists(p):
            return False
    flush_dir(p.parent)
    remove_empty_folders(root, name)
    return True


class Installed(NamedTuple):
    backup: Path  # the copy on the computer
    kept: list[str]  # old files that changed during the update or could not be removed


def install(root: Path, package: Package, reviewed: Plan, backup_root: Path, check=lambda: None, progress=lambda x: None):
    """The caller validates the physical drive identity before and during writes."""
    with exclusive(root, check):
        return _install(root, package, reviewed, backup_root, check, progress)


def _install(root, package, reviewed, backup_root, check, progress):
    if reviewed.digest != package.digest or reviewed.version != package.version:
        raise Refused("The selected package changed.")
    check()
    if target(root, META + "/pending.json").exists() or receipt(root) != reviewed.before:
        raise Refused("The drive changed since review; review it again.")
    op = uuid.uuid4().hex
    tx = target(root, META + "/transactions/" + op)
    local = backup_root / op
    if local.resolve().is_relative_to(root.resolve()):
        raise Refused("Computer backup cannot be stored on the update stick.")
    # Backup all old files before any program file changes. Keep a separate computer copy.
    bytes_needed = 0
    for c in reviewed.changes:
        p = target(root, c["name"])
        if file_hash(p) != c["old"]:
            raise Refused(f"File changed since review: {c['name']}")
        bytes_needed += (len(package.files[c["name"]]) if c["new"] else 0) + (p.stat().st_size if c["old"] else 0)
    # A user or another application could change a file that was already
    # current after the review. Do not report a successful mixed release.
    for name in reviewed.same:
        if file_hash(target(root, name)) != sha(package.files[name]):
            raise Refused(f"File changed since review: {name}")
    if shutil.disk_usage(root).free < bytes_needed + 8*1024*1024:
        raise Refused("Not enough free USB space for staging and recovery.")
    local.mkdir(parents=True, exist_ok=False)
    check()
    tx.mkdir(parents=True, exist_ok=False)
    for c in reviewed.changes:
        check()
        if c["old"] is not None:
            body = target(root, c["name"]).read_bytes()
            if sha(body) != c["old"]:
                raise Refused("A file changed while backing up.")
            for dest in (tx, local):
                if dest == tx:
                    check()
                write_file(target(dest, "backup/" + c["name"]), body, None)
    journal = {"id": op, "before": reviewed.before, "changes": reviewed.changes,
               "version": package.version}
    write_file(target(local, "recovery.json"), encode(journal), None)
    check()
    pending = target(root, META + "/pending.json")
    # The OS lock excludes concurrent updates. Publish the complete journal
    # atomically before touching any application files.
    write_file(pending, encode(journal), None)
    writes = [c for c in reviewed.changes if c["new"] is not None]
    removals = [c for c in reviewed.changes if c["new"] is None]
    try:
        for c in writes:
            check()
            progress("Installing " + c["name"])
            write_file(target(root, c["name"]), package.files[c["name"]], c["old"])
        check()
        for c in writes:
            if file_hash(target(root, c["name"])) != c["new"]:
                raise Refused("Final verification failed.")
        managed = dict(reviewed.before["files"])
        for c in writes:
            if c["name"] != MIDI:
                managed[c["name"]] = c["new"]
        for name in reviewed.same:
            if name != MIDI:
                if file_hash(target(root, name)) != sha(package.files[name]):
                    raise Refused(f"Previously current file changed during installation: {name}")
                managed[name] = sha(package.files[name])
        # Every new file is verified. Only now remove the old files that they replace. The update is complete without
        # that. An old file that cannot be removed stays in the receipt too, so the next review offers it again.
        kept = []
        for c in removals:
            check()
            progress("Removing " + c["name"])
            if remove_old_file(root, c["name"], c["old"]):
                managed.pop(c["name"], None)
            else:
                managed[c["name"]] = c["old"]
                kept.append(c["name"])
        check()
        record = target(root, META + "/receipt.json")
        write_file(record, encode({"version": package.version, "files": managed}), file_hash(record))
        check()
        os.replace(pending, target(tx, "completed.json"))
        flush_dir(tx)
        flush_dir(pending.parent)
        return Installed(local, kept)
    except Exception:
        # Deliberately keep the journal and backups. Recovery is explicit.
        raise


def recover(root: Path, check=lambda: None, progress=lambda x: None):
    with exclusive(root, check):
        return _recover(root, check, progress)


def changed_by_others(root, change):
    """True if there is something else in the place of an old file that the update was to remove. The update never
    writes to these, so it is the user's or another program's and stays as it is."""
    if change["new"] is not None or old_file_hash(root, change["name"]) in (change["old"], None):
        return False
    p = root / change["name"]
    return p.parent.is_dir() and any(x.name.casefold() == p.name.casefold() for x in p.parent.iterdir())


def _recover(root, check, progress):
    """Returns the old files that it left alone, because the user or another program changed them."""
    check()
    pending = target(root, META + "/pending.json")
    j = read_json(pending)
    if not j or not re.fullmatch(r"[0-9a-f]{32}", j["id"]):
        raise Refused("No valid interrupted update found.")
    tx = target(root, META + "/transactions/" + j["id"])
    # Validate every path/hash before changing anything, including backup contents.
    seen = set()
    for c in j["changes"]:
        name = c["name"]
        hashes = [h for h in (c["old"], c["new"]) if h is not None]  # None: no such file before or after.
        if not allowed(name) or name in seen or not hashes or not all(HASH.fullmatch(h) for h in hashes):
            raise Refused("Invalid recovery journal.")
        seen.add(name)
        if not changed_by_others(root, c) and file_hash(target(root, name)) not in (c["old"], c["new"]):
            raise Refused(f"Changed after interruption; left untouched: {name}")
        if c["old"] is not None and file_hash(target(tx, "backup/" + name)) != c["old"]:
            raise Refused(f"Backup missing or damaged: {name}")
    left = []
    for c in reversed(j["changes"]):
        check()
        if changed_by_others(root, c):
            left.append(c["name"])
            continue
        p = target(root, c["name"])
        live = file_hash(p)
        if live == c["old"]:
            continue
        if live != c["new"]:
            raise Refused(f"Changed during recovery: {c['name']}")
        progress("Restoring " + c["name"])
        if c["old"] is None:
            p.unlink()  # Only an exact installer-created file, never a folder.
            flush_dir(p.parent)
        else:
            write_file(p, target(tx, "backup/" + c["name"]).read_bytes(), c["new"])
    check()
    record = target(root, META + "/receipt.json")
    write_file(record, encode(j["before"]), file_hash(record))
    check()
    os.replace(pending, target(tx, "rolled-back.json"))
    flush_dir(tx)
    flush_dir(pending.parent)
    return left
