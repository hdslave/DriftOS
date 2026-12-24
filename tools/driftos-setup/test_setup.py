import errno
import hashlib
import io
import itertools
import json
import os
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from collections import namedtuple
from contextlib import ExitStack, contextmanager
from pathlib import Path
import zipfile

import drives
import setup_core as core
from setup_core import (CHORD_BANK, Package, Refused, MIDI, META, RETIRED, plan, install, recover, retired_files,
                        target, sha, receipt, exclusive)

LIST = Path(__file__).resolve().parent.parent / "retired-plugins.tsv"
OLD, NEW = "Plugins/minitonic.clap", "Plugins/Fonic.clap"
OLD_DOCS = [f"PluginDocs/Minitonic-docs/{name}" for name in ("LICENSES.txt", "README.txt")]
NEW_DOCS = [f"PluginDocs/Fonic-docs/{name}" for name in ("LICENSES.txt", "README.txt")]
PLUGINS = "driftos-data/driftos-docs/PLUGINS.txt"


def program(version, owner=b"APPINFO\0", magic=b"AINF\x01\0"):
    """A 32-bit ARM ELF header and the notes of a real build: the linker's build ID, then the app-info note."""
    info = magic + struct.pack("<H", 132) + b"DriftOS".ljust(48, b"\0") + version.encode().ljust(24, b"\0") + bytes(48)
    notes = (struct.pack("<3I", 4, 6, 3) + b"GNU\0" + b"abcdef\0\0"
             + struct.pack("<3I", len(owner), len(info), 1) + owner + info)
    head = bytearray(b"\x7fELF\x01\x01" + bytes(12) + b"\x28\x00" + bytes(32))
    struct.pack_into("<I", head, 28, 52)
    struct.pack_into("<HH", head, 42, 32, 2)
    return (bytes(head) + struct.pack("<8I", 1, 0, 0, 0, 52, 52, 5, 4)
            + struct.pack("<8I", 4, 116, 0, 0, len(notes), len(notes), 4, 4) + notes)


def stick_zip(version="0.0.6-alpha", **changes):
    """A small stick package: its file name, ZIP and checksum file."""
    files = {"driftos": program(version), "autoexec.bin": b"b" * 512,
             MIDI: b"default MIDI", "Plugins/Anvil.clap": b"official",
             "driftos-data/driftos-docs/INSTALL.txt": b"docs"}
    files.update(changes)
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as z:
        for k, v in files.items():
            z.writestr(k, v)
    name = f"driftos-{version}-stick.zip"
    return name, buf.getvalue(), f"{sha(buf.getvalue())}  {name}\n".encode()


def package(version="0.0.6-alpha", **changes):
    name, archive, checksums = stick_zip(version, **changes)
    return Package.read(archive, checksums, name)


def retired(*lines):
    """RETIRED.tsv with one line per (old file, replacement, content of a released version)."""
    return ("# old file\treplacement\trelease\tsha256\n"
            + "".join(f"{old}\t{new}\t1.0\t{sha(content)}\n" for old, new, content in lines)).encode()


def old_release(**changes):
    """A package from before the rename."""
    return package("0.0.7", **{OLD: b"released 2", OLD_DOCS[0]: b"licenses", OLD_DOCS[1]: b"readme", **changes})


def renamed(version="0.0.8", **changes):
    """A package whose plug-in and documents have new names, with two released versions of the old plug-in."""
    lines = retired((OLD, NEW, b"released 1"), (OLD, NEW, b"released 2"), (OLD_DOCS[0], NEW_DOCS[0], b"licenses"),
                    (OLD_DOCS[1], NEW_DOCS[1], b"readme"))
    return package(version, **{NEW: b"renamed", NEW_DOCS[0]: b"new licenses", NEW_DOCS[1]: b"new readme",
                               RETIRED: lines, **changes})


class Unplugged(Exception):
    pass


def after(count):
    """A drive check that fails once it has run `count` times."""
    calls = iter(range(count))
    def check():
        if next(calls, None) is None:
            raise Unplugged
    return check


@contextmanager
def undeletable(*paths):
    """Files that this computer refuses to delete: held open on Windows, locked on a Mac, simulated elsewhere."""
    unlink = os.unlink
    def refuse(path, **options):
        if Path(path) in paths:
            raise PermissionError(errno.EPERM, "Operation not permitted", str(path))
        unlink(path, **options)
    with ExitStack() as stack:
        if os.name == "nt":
            for p in paths:
                stack.enter_context(p.open("rb"))
        elif hasattr(os, "chflags"):
            for p in paths:
                os.chflags(p, stat.UF_IMMUTABLE)
                stack.callback(os.chflags, p, 0)
        else:
            stack.enter_context(patch.object(os, "unlink", refuse))
        yield


@contextmanager
def failing(count, gone, late):
    """The file operation after `count` others fails, before its effect or `late`. With `gone`, so do all later ones."""
    calls, faults = itertools.count(), []
    operations = {name: getattr(os, name) for name in ("mkdir", "replace", "rmdir", "unlink")}
    operations["fsync"] = lambda _: None  # Only its place among the others matters here, and it is slow.
    def wrap(operation):
        def run(*args, **options):
            n = next(calls)
            if n < count or n > count and not gone:
                return operation(*args, **options)
            faults.append(n)
            if late and n == count:
                operation(*args, **options)
            raise OSError(errno.EIO, "simulated drive failure")
        return run
    with patch.multiple(os, **{name: wrap(operation) for name, operation in operations.items()}):
        yield faults


class WindowsDriveDiscoveryTests(unittest.TestCase):
    def test_windows_drive_query_starts_powershell_without_a_console(self):
        no_window = 0x08000000  # CREATE_NO_WINDOW is only exposed by subprocess on Windows.
        volumes = [{"letter": "E", "id": "usb-1", "label": "DriftOS"}]
        with (patch.object(drives.sys, "platform", "win32"),
              patch.object(subprocess, "CREATE_NO_WINDOW", no_window, create=True),
              patch.object(subprocess, "check_output", return_value=json.dumps(volumes).encode()) as output):
            self.assertEqual(list(drives.windows_drives()), [drives.Drive(Path("E:\\"), "usb-1", "DriftOS")])
        self.assertEqual(output.call_args.args[0][:3], ["powershell.exe", "-NoProfile", "-NonInteractive"])
        self.assertEqual(output.call_args.kwargs["creationflags"], no_window)

    @unittest.skipUnless(sys.platform == "win32", "requires Windows process creation")
    def test_windows_command_has_no_console_window(self):
        # Exercise the real launcher on Windows CI without querying or writing a drive.
        out = drives.command([sys.executable, "-c",
                              "import ctypes; print(ctypes.windll.kernel32.GetConsoleWindow() == 0)"])
        self.assertEqual(out.strip(), b"True")


class InstallerTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name) / "stick"
        self.root.mkdir()
        self.backup = Path(self.tmp.name) / "computer"

    def tearDown(self):
        self.tmp.cleanup()

    def put(self, name, content):
        p = self.root / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(content)

    def get(self, name):
        return (self.root / name).read_bytes()

    def test_fresh_then_update_and_preserve(self):
        first = package()
        install(self.root, first, plan(self.root, first), self.backup)
        self.put("driftos-data/driftos/Projects/song.prj", b"real project")
        self.put(MIDI, b"custom MIDI")
        self.put("Plugins/third-party.clap", b"custom plugin")
        self.put("Presets/Plugins/my-preset", b"custom preset")
        second = package("0.0.7-alpha", **{"Plugins/Anvil.clap": b"updated", MIDI: b"new default"})
        p = plan(self.root, second)
        self.assertIn(MIDI, p.keep)
        backup = install(self.root, second, p, self.backup).backup
        self.assertEqual(self.get("driftos"), second.files["driftos"])
        self.assertEqual(self.get("Plugins/Anvil.clap"), b"updated")
        self.assertEqual((backup / "backup/Plugins/Anvil.clap").read_bytes(), b"official")
        self.assertEqual(self.get("driftos-data/driftos/Projects/song.prj"), b"real project")
        self.assertEqual(self.get("Plugins/third-party.clap"), b"custom plugin")
        self.assertEqual(self.get("Presets/Plugins/my-preset"), b"custom preset")
        self.assertEqual(self.get(MIDI), b"custom MIDI")

    def test_install_and_update_the_packaged_chord_bank_without_replacing_user_sets(self):
        user = "driftos-data/driftos/Chords/User.tsv"
        self.put(user, b"my chords")
        first = package(**{CHORD_BANK: b"first MIDI bank"})
        install(self.root, first, plan(self.root, first), self.backup)
        self.assertEqual(self.get(CHORD_BANK), b"first MIDI bank")

        second = package("0.0.7-alpha", **{CHORD_BANK: b"next MIDI bank"})
        install(self.root, second, plan(self.root, second), self.backup)
        self.assertEqual(self.get(CHORD_BANK), b"next MIDI bank")
        self.assertEqual(self.get(user), b"my chords")
        without_bank = package("0.0.7")
        install(self.root, without_bank, plan(self.root, without_bank), self.backup)
        self.assertEqual(self.get(CHORD_BANK), b"next MIDI bank")
        with self.assertRaisesRegex(Refused, "Unexpected package entry"):
            package(**{user: b"replacement"})

    def test_the_version_on_the_stick_comes_from_its_program(self):
        self.assertIsNone(plan(self.root, package()).installed)
        for installed, downgrade in (("0.0.5", False), ("0.0.6-alpha", False), ("0.0.6", True), ("0.0.10", True)):
            self.put("driftos", program(installed))
            p = plan(self.root, package("0.0.6-alpha"))
            self.assertEqual((p.installed, p.downgrade), (installed, downgrade))
        # The same number with a different program: which one is newer cannot be told.
        self.put("driftos", program("0.0.6-alpha") + b"a later build")
        p = plan(self.root, package("0.0.6-alpha"))
        self.assertEqual((p.other_build, p.downgrade), (True, False))
        self.put("driftos", program("0.0.6-alpha"))
        self.assertFalse(plan(self.root, package("0.0.6-alpha")).other_build)
        # The receipt keeps the version Setup installed last. A program copied by hand afterwards counts.
        p = package("0.0.7")
        install(self.root, p, plan(self.root, p), self.backup)
        self.assertEqual(receipt(self.root)["version"], "0.0.7")
        self.put("driftos", program("0.0.8"))
        self.assertTrue(plan(self.root, p).downgrade)

    def test_a_program_without_a_readable_version_is_never_a_downgrade(self):
        whole = program("9.9.9")
        self.put("driftos", whole)
        self.assertEqual(core.program_version(self.root / "driftos"), "9.9.9")
        odd = [b"", b"plain text", whole[:-60], whole.replace(b"\x7fELF\x01", b"\x7fELF\x02"),
               program("9.9.9", owner=b"OTHERAP\0"), program("9.9.9", magic=b"AINF\x02\0"), program("nine")]
        for content in odd:
            self.put("driftos", content)
            p = plan(self.root, package())
            self.assertEqual((p.installed, p.downgrade), (None, False), content[:80])

    def test_a_file_of_endless_notes_is_given_up_quickly(self):
        head = bytearray(program("0.0.8")[:52])
        core.struct.pack_into("<HH", head, 42, 32, 32)
        size = 4_000_000
        self.put("driftos", bytes(head) + struct.pack("<8I", 4, 1076, 0, 0, size, size, 4, 4) * 32 + bytes(size))
        reads = []
        with patch.object(core.struct, "unpack", side_effect=lambda *a: reads.append(a) or struct.unpack_from(*a)):
            self.assertIsNone(core.program_version(self.root / "driftos"))
        self.assertLess(len(reads), 200)

    def test_legacy_conflicts_are_preserved(self):
        self.put("autoexec.bin", b"custom menu")
        self.put("Plugins/Anvil.clap", b"custom collision")
        self.put("hdslaveos-sp16-data/hdslaveos-sp16/song", b"old project")
        p = package()
        review = plan(self.root, p)
        self.assertIn("Plugins/Anvil.clap", review.conflicts)
        self.assertIn("autoexec.bin", review.keep)
        install(self.root, p, review, self.backup)
        self.assertEqual(self.get("autoexec.bin"), b"custom menu")
        self.assertEqual(self.get("Plugins/Anvil.clap"), b"custom collision")
        self.assertEqual(self.get("hdslaveos-sp16-data/hdslaveos-sp16/song"), b"old project")

    def test_legacy_bundle_hashes_allow_matching_upgrade(self):
        self.put("autoexec.bin", b"legacy")
        self.put("Plugins/Anvil.clap", b"old official plugin")
        self.put("driftos-data/driftos-docs/BOOTMENU.txt", f"autoexec.bin  SHA-256 {sha(b'legacy')}\n".encode())
        self.put("driftos-data/driftos-docs/PLUGINS.txt", f"Plugins/Anvil.clap  SHA-256 {sha(b'old official plugin')}\n".encode())
        p = package()
        review = plan(self.root, p)
        self.assertTrue(any(c["name"] == "Plugins/Anvil.clap" for c in review.changes))
        self.assertTrue(any(c["name"] == "autoexec.bin" for c in review.changes))
        self.put("Plugins/Anvil.clap", b"modified custom plugin")
        self.assertIn("Plugins/Anvil.clap", plan(self.root, p).conflicts)

    def test_explicit_replacement_backed_up(self):
        self.put("autoexec.bin", b"old")
        self.put("Plugins/Anvil.clap", b"old plugin")
        p = package()
        review = plan(self.root, p, replace_untracked=True, bootmenu=True)
        b = install(self.root, p, review, self.backup).backup
        self.assertEqual((b / "backup/autoexec.bin").read_bytes(), b"old")
        self.assertEqual((b / "backup/Plugins/Anvil.clap").read_bytes(), b"old plugin")

    def test_insufficient_space_refuses_before_copy(self):
        self.put("driftos", b"original")
        p = package()
        usage = namedtuple("usage", "total used free")(100,100,0)
        with patch("setup_core.shutil.disk_usage", return_value=usage):
            with self.assertRaises(Refused):
                install(self.root, p, plan(self.root, p), self.backup)
        self.assertEqual(self.get("driftos"), b"original")
        self.assertFalse((self.root / META / "pending.json").exists())

    def test_concurrent_installer_refused(self):
        p = package()
        review = plan(self.root, p)
        with exclusive(self.root, lambda: None):
            with self.assertRaises(Refused):
                install(self.root, p, review, self.backup)
        self.assertFalse((self.root / "driftos").exists())

    def test_corrupt_backup_refuses_recovery(self):
        self.put("driftos", b"old")
        p = package()
        def interrupt(msg):
            if "driftos-data/" in msg:
                raise RuntimeError("disconnect")
        with self.assertRaises(RuntimeError):
            install(self.root, p, plan(self.root, p), self.backup, progress=interrupt)
        j = json.loads((self.root / META / "pending.json").read_bytes())
        (self.root / META / "transactions" / j["id"] / "backup/driftos").write_bytes(b"wrong")
        with self.assertRaises(Refused):
            recover(self.root)
        self.assertEqual(self.get("driftos"), p.files["driftos"])

    def test_changed_after_review_refusal(self):
        p = package()
        self.put("driftos", b"old")
        review = plan(self.root, p)
        self.put("driftos", b"new user modification")
        with self.assertRaises(Refused):
            install(self.root, p, review, self.backup)
        self.assertEqual(self.get("driftos"), b"new user modification")

    def test_previously_current_file_changed_after_review(self):
        p = package()
        self.put("autoexec.bin", p.files["autoexec.bin"])
        review = plan(self.root, p)
        self.put("autoexec.bin", b"user changed menu")
        with self.assertRaises(Refused):
            install(self.root, p, review, self.backup)
        self.assertEqual(self.get("autoexec.bin"), b"user changed menu")
        self.assertFalse((self.root / "driftos").exists())

    def test_interrupted_update_restores_only_installer_files(self):
        self.put("driftos", b"old app")
        self.put("driftos-data/driftos/Projects/track", b"music")
        p = package()
        review = plan(self.root, p)
        def interrupt(msg):
            if "driftos-data/" in msg:
                raise RuntimeError("simulated disconnect")
        with self.assertRaises(RuntimeError):
            install(self.root, p, review, self.backup, progress=interrupt)
        self.assertTrue((self.root / META / "pending.json").is_file())
        self.assertEqual(self.get("driftos"), p.files["driftos"])
        recover(self.root)
        self.assertEqual(self.get("driftos"), b"old app")
        self.assertEqual(self.get("driftos-data/driftos/Projects/track"), b"music")
        self.assertFalse((self.root / "Plugins/Anvil.clap").exists())
        self.assertFalse((self.root / META / "pending.json").exists())

    def test_recovery_refuses_after_manual_edit(self):
        self.put("driftos", b"old")
        p = package()
        def interrupt(msg):
            if "driftos-data/" in msg:
                raise RuntimeError("disconnect")
        with self.assertRaises(RuntimeError):
            install(self.root, p, plan(self.root, p), self.backup, progress=interrupt)
        self.put("driftos", b"new manual edit")
        with self.assertRaises(Refused):
            recover(self.root)
        self.assertEqual(self.get("driftos"), b"new manual edit")

    def tree(self):
        """Every file of the stick except Setup's own records and what a failed write left of its temporary file."""
        return {p.relative_to(self.root).as_posix(): p.read_bytes() for p in self.root.rglob("*")
                if p.is_file() and META not in p.parts and not p.name.startswith(".driftos-temp-")}

    def pending(self):
        return (self.root / META / "pending.json").exists()

    def removed(self, review):
        return [c["name"] for c in review.changes if c["new"] is None]

    def update(self, release, **options):
        return install(self.root, release, plan(self.root, release, **options), self.backup)

    def test_renamed_release_replaces_the_files_setup_installed(self):
        # The old files are not in the package's list, so only the receipt identifies them.
        self.update(old_release(**{OLD: b"a build Setup installed", OLD_DOCS[1]: b"its readme"}))
        self.put("Presets/Plugins/minitonic.clap", b"released 2")
        self.put("Samples/minitonic.clap", b"released 2")
        self.put("Plugins/copy of minitonic.clap", b"released 2")
        release = renamed()
        review = plan(self.root, release)
        self.assertEqual(self.removed(review), [OLD_DOCS[0], OLD_DOCS[1], OLD])
        self.assertEqual(review.replaced_by, {OLD: NEW, OLD_DOCS[0]: NEW_DOCS[0], OLD_DOCS[1]: NEW_DOCS[1]})
        self.assertEqual((review.conflicts, review.superseded), ([], []))
        before = self.tree()
        local, kept = install(self.root, release, review, self.backup)
        self.assertEqual(kept, [])

        expected = {**before, **release.files}
        for name in (OLD, *OLD_DOCS):
            del expected[name]
        self.assertEqual(self.tree(), expected)
        self.assertFalse((self.root / "PluginDocs/Minitonic-docs").exists())
        stick, = (p for p in (self.root / META / "transactions").iterdir() if p.name == local.name)
        for name in (OLD, *OLD_DOCS):
            for copy in (stick, local):
                self.assertEqual((copy / "backup" / name).read_bytes(), before[name])
            self.assertNotIn(name, receipt(self.root)["files"])
        self.assertEqual(receipt(self.root)["files"][NEW], sha(b"renamed"))
        again = plan(self.root, release)
        self.assertEqual((again.changes, again.superseded, again.replaced_by), ([], [], {}))

    def test_renamed_release_replaces_a_released_file_setup_did_not_install(self):
        for content in (b"released 1", b"released 2"):
            with self.subTest(content=content):
                self.put(OLD, content)
                self.update(renamed())
                self.assertFalse((self.root / OLD).exists())
                self.assertEqual(self.get(NEW), b"renamed")
        # The bundle list of an unzipped stick identifies a release too.
        self.put(OLD, b"released 3")
        self.assertEqual(plan(self.root, renamed()).superseded, [OLD])
        self.put(PLUGINS, f"{OLD}  SHA-256 {sha(b'released 3')}\n".encode())
        self.assertEqual(self.removed(plan(self.root, renamed())), [OLD])

    def test_changed_old_files_are_kept_and_named(self):
        self.update(old_release())
        self.put(OLD, b"my own build")
        self.put(OLD_DOCS[1], b"my notes")
        self.put("PluginDocs/Minitonic-docs/tips.txt", b"mine too")
        release = renamed()
        # Replacing conflicting release files does not remove a changed old file.
        for options in ({}, {"replace_untracked": True, "bootmenu": True}):
            review = plan(self.root, release, **options)
            self.assertEqual(self.removed(review), [OLD_DOCS[0]])
            self.assertEqual(review.superseded, [OLD_DOCS[1], OLD])
            self.assertEqual(review.replaced_by[OLD], NEW)
        install(self.root, release, review, self.backup)
        self.assertEqual(self.get(OLD), b"my own build")
        self.assertEqual(self.get(NEW), b"renamed")
        self.assertFalse((self.root / OLD_DOCS[0]).exists())
        self.assertEqual(self.get(OLD_DOCS[1]), b"my notes")
        self.assertEqual(self.get("PluginDocs/Minitonic-docs/tips.txt"), b"mine too")
        again = plan(self.root, release)
        self.assertEqual((again.changes, again.superseded), ([], [OLD_DOCS[1], OLD]))

    def test_documentation_folder_stays_until_it_is_empty(self):
        self.update(old_release())
        self.put("PluginDocs/Minitonic-docs/tips.txt", b"mine")
        self.update(renamed())
        self.assertEqual([p.name for p in (self.root / "PluginDocs/Minitonic-docs").iterdir()], ["tips.txt"])

    def test_old_file_stays_without_an_installed_replacement(self):
        self.put(OLD, b"released 1")
        for label, release in (("replacement not in the package", package(**{RETIRED: renamed().files[RETIRED]})),
                               ("no list in the package", package(**{NEW: b"renamed"})),
                               ("old file still in the package", renamed(**{OLD: b"released 1"}))):
            with self.subTest(label=label):
                review = plan(self.root, release)
                self.assertEqual((self.removed(review), review.superseded), ([], []))
                self.update(release)
                self.assertEqual(self.get(OLD), b"released 1")
                (self.root / NEW).unlink(missing_ok=True)
        # The package holds the replacement, but a custom file of that name is kept in its place.
        self.put(NEW, b"custom")
        review = plan(self.root, renamed())
        self.assertIn(NEW, review.conflicts)
        self.assertEqual((self.removed(review), review.superseded), ([], [OLD]))
        self.assertEqual(self.removed(plan(self.root, renamed(), replace_untracked=True)), [OLD])

    def test_only_a_regular_file_with_the_exact_old_name_is_removed(self):
        for label, name in (("folder", OLD + "/Contents"), ("another spelling", "Plugins/MINITONIC.clap")):
            with self.subTest(label=label):
                self.put(name, b"released 1")
                review = plan(self.root, renamed())
                self.assertEqual((self.removed(review), review.superseded), ([], [OLD]))
                self.update(renamed())
                self.assertEqual(self.get(name), b"released 1")
                shutil.rmtree(self.root / "Plugins")

    def test_current_packages_remove_nothing(self):
        """The repository's list, with a package that still has the old names or neither name."""
        lines = LIST.read_bytes()
        files = retired_files(package(**{RETIRED: lines}))
        self.assertEqual(files[OLD][0], NEW)
        for old in files:
            self.put(old, old.encode())
        for release in (package("0.0.8", **{RETIRED: lines}),
                        package("0.0.8", **{RETIRED: lines, **{old: old.encode() for old in files}}),
                        package("0.0.8", **{RETIRED: lines, **{old: b"next version" for old in files}})):
            review = plan(self.root, release)
            self.assertEqual((self.removed(review), review.superseded, review.replaced_by), ([], [], {}))
            before = self.tree()
            self.update(release)
            self.assertLessEqual(before.keys(), self.tree().keys())

    def test_repository_list_is_consistent(self):
        lines = [line.split("\t") for line in LIST.read_text(encoding="utf-8").splitlines() if not line.startswith("#")]
        self.assertEqual(len({(old, digest) for old, _, _, digest in lines}), len(lines))
        files = retired_files(package(**{RETIRED: LIST.read_bytes()}))
        self.assertEqual(sum(len(released) for _, released in files.values()), len(lines))
        self.assertFalse(files.keys() & {new for new, _ in files.values()})
        # Every release that installs Slink's old file in the shared plug-in folder.
        slink = [release for old, _, release, _ in lines if old == "Plugins/TB-MPC-3-P-0.clap"]
        self.assertEqual(slink, ["Slink 0.9." + patch for patch in "11 15 16 19 20 21 22 23 25 26 27 28 30 31".split()])

    def test_invalid_list_is_refused(self):
        digest = sha(b"released 1")
        for label, line in (("preset", f"Presets/Plugins/a.clap\t{NEW}\t1\t{digest}"),
                            ("sample", f"Samples/a.wav\tSamples/b.wav\t1\t{digest}"),
                            ("project", f"driftos-data/driftos/Projects/a\t{NEW}\t1\t{digest}"),
                            ("program", f"driftos\tautoexec.bin\t1\t{digest}"),
                            ("sampler notice",
                             f"driftos-data/driftos-docs/a\tdriftos-data/driftos-docs/b\t1\t{digest}"),
                            ("traversal", f"Plugins/../driftos\t{NEW}\t1\t{digest}"),
                            ("other folder", f"{OLD}\t{NEW_DOCS[0]}\t1\t{digest}"),
                            ("same name", f"{OLD}\tPlugins/MINITONIC.clap\t1\t{digest}"),
                            ("hash", f"{OLD}\t{NEW}\t1\t{digest[1:]}"),
                            ("columns", f"{OLD}\t{NEW}\t{digest}"),
                            ("two replacements", f"{OLD}\t{NEW}\t1\t{digest}\n{OLD}\tPlugins/B.clap\t2\t{digest}")):
            with self.subTest(label=label), self.assertRaises(Refused):
                plan(self.root, renamed(**{RETIRED: line.encode()}))

    def interrupt(self, change=None):
        """Interrupt an update after each of its drive checks and recover it, until one update completes. Another
        program does `change` to the first old document while the files are written. Returns what the update kept."""
        self.put("driftos-data/driftos/Projects/track", b"music")
        self.put("Presets/Plugins/mine", b"preset")
        before, record = self.tree(), receipt(self.root)
        release = renamed()
        new = [name for name in release.files if before.get(name) != release.files[name]]
        interrupted = removed = 0
        for count in range(1000):
            changed = []
            def progress(_):
                if change and not changed:
                    change(self.root / OLD_DOCS[0])
                    changed.append(OLD_DOCS[0])
            try:
                kept = install(self.root, release, plan(self.root, release), self.backup, after(count), progress).kept
                break
            except Unplugged:
                pass
            now = self.tree()
            if OLD not in now or OLD_DOCS[1] not in now:
                removed += 1
                self.assertEqual({name: now.get(name) for name in new}, {name: release.files[name] for name in new})
            if self.pending():
                interrupted += 1
                try:
                    left = recover(self.root, after(count % 23))
                except Unplugged:  # Recovery itself can be interrupted and repeated.
                    left = recover(self.root)
                self.assertEqual(left, changed)
            expected = dict(before)
            if changed:
                del expected[OLD_DOCS[0]]
                expected.update({name: data for name, data in now.items() if name.casefold().startswith(
                    OLD_DOCS[0].casefold())})
            self.assertEqual(self.tree(), expected)
            self.assertEqual(receipt(self.root), record)
            if changed:
                shutil.rmtree((self.root / OLD_DOCS[0]).parent)
                for name in OLD_DOCS:
                    self.put(name, before[name])
        self.assertGreater(interrupted, len(new))
        self.assertGreaterEqual(removed, 1)
        self.assertEqual(receipt(self.root)["version"], release.version)
        self.assertEqual({name: self.get(name) for name in new}, {name: release.files[name] for name in new})
        return kept

    def test_old_files_go_last_and_an_interruption_recovers_exactly(self):
        self.update(old_release())
        self.assertEqual(self.interrupt(), [])
        self.assertFalse(any((self.root / name).exists() for name in (OLD, *OLD_DOCS)))

    def test_interruption_recovers_exactly_beside_an_old_file_that_cannot_be_deleted(self):
        for locked in (OLD, OLD_DOCS[1]):
            with self.subTest(locked=locked):
                self.update(old_release())
                with undeletable(self.root / locked):
                    self.assertEqual(self.interrupt(), [locked])
                self.assertEqual([name for name in (*OLD_DOCS, OLD) if (self.root / name).exists()], [locked])
                shutil.rmtree(self.root)
                self.root.mkdir()

    # What another program can do to an old file while Setup works.
    @staticmethod
    def edit(path):
        path.write_bytes(b"edited just now")

    @staticmethod
    def make_folder(path):
        path.unlink()
        path.mkdir()
        (path / "mine.txt").write_bytes(b"mine")

    @staticmethod
    def respell(path):
        path.rename(path.with_name(path.name.lower()))

    def test_interruption_recovers_exactly_beside_an_old_file_changed_during_the_update(self):
        for change in (self.edit, self.make_folder, self.respell):
            with self.subTest(change=change.__name__):
                self.update(old_release())
                self.assertEqual(self.interrupt(change), [OLD_DOCS[0]])
                shutil.rmtree(self.root)
                self.root.mkdir()

    def test_recovery_leaves_only_what_somebody_put_in_the_place_of_an_old_file(self):
        self.update(old_release())
        before = self.tree()
        release = renamed()
        def stop(message):
            if message == "Removing " + OLD:
                raise Unplugged
        with self.assertRaises(Unplugged):
            install(self.root, release, plan(self.root, release), self.backup, progress=stop)
        # A folder with another spelling holds no such file. Nothing changes until the user has looked at it.
        self.put("PluginDocs/minitonic-docs/mine.txt", b"mine")
        now = self.tree()
        with self.assertRaisesRegex(Refused, "Conflicting filename"):
            recover(self.root)
        self.assertEqual(self.tree(), now)
        self.assertTrue(self.pending())
        shutil.rmtree(self.root / "PluginDocs/minitonic-docs")
        # The user's own file with the old name stays. Setup restores the other one.
        self.put(OLD_DOCS[1], b"my notes")
        self.assertEqual(recover(self.root), [OLD_DOCS[1]])
        self.assertEqual(self.tree(), {**before, OLD_DOCS[1]: b"my notes"})
        self.assertFalse(self.pending())

    @unittest.skipIf(os.name == "nt", "a folder with an open file cannot be moved")
    def test_recovery_restores_every_old_file_although_the_drive_was_gone_for_a_moment(self):
        self.update(old_release())
        before = self.tree()
        release = renamed()
        away = self.root.with_name("away")
        def stop(message):
            if message == "Removing " + OLD:
                raise Unplugged
        for count in range(20):
            with self.assertRaises(Unplugged):
                install(self.root, release, plan(self.root, release), self.backup, progress=stop)
            self.assertFalse(any((self.root / name).exists() for name in OLD_DOCS))
            calls = itertools.count()
            def check():
                n = next(calls)
                if n == count:
                    self.root.rename(away)
                elif n == count + 1:
                    away.rename(self.root)
            try:
                recover(self.root, check)
            except (Refused, OSError):
                pass
            if away.exists():
                away.rename(self.root)
            if self.pending():
                recover(self.root)
            self.assertEqual(self.tree(), before)

    def test_a_failing_file_operation_ends_in_a_verified_or_an_exactly_recovered_stick(self):
        self.update(old_release())
        before, record = self.tree(), receipt(self.root)
        release = renamed()
        updated = {**before, **release.files}
        for name in (OLD, *OLD_DOCS):
            del updated[name]
        base = self.root.with_name("base")
        self.root.rename(base)
        for gone, late in ((False, False), (False, True), (True, False)):
            finished, recovered, all_kept = 0, 0, set()
            for count in itertools.count():
                shutil.copytree(base, self.root)
                kept = None
                with self.subTest(gone=gone, late=late, count=count), failing(count, gone, late) as faults:
                    try:
                        kept = install(self.root, release, plan(self.root, release), self.backup).kept
                    except OSError:
                        pass
                if kept is not None:
                    finished += 1
                    all_kept.update(kept)
                    self.assertFalse(self.pending())
                    self.assertEqual(self.tree(), {**updated, **{name: before[name] for name in kept}})
                    self.assertEqual({name for name in receipt(self.root)["files"] if name in before},
                                     {name for name in before if name != MIDI and (name in updated or name in kept)})
                elif self.pending():
                    recovered += 1
                    with failing(count % 19, gone, late):
                        try:
                            recover(self.root)
                        except OSError:
                            pass
                    if self.pending():
                        recover(self.root)
                    self.assertEqual(self.tree(), before)
                    self.assertEqual(receipt(self.root), record)
                else:  # It failed before the first change, or at the very last step.
                    self.assertIn(self.tree(), (before, updated))
                shutil.rmtree(self.root)
                if not faults:
                    break
            # On a drive that is gone, only errors that the update ignores (a folder's fsync, not used on Windows) let
            # another run finish than the last one, which had no fault.
            self.assertGreaterEqual(finished, 1 if gone else 2)
            self.assertGreater(recovered, len(release.files))
            # Only a refused deletion leaves an old file. A drive that is gone never passes for a finished update.
            self.assertEqual(all_kept, set() if gone or late else {OLD, *OLD_DOCS})

    def test_old_file_that_cannot_be_deleted_does_not_stop_the_update(self):
        # The new package brings its own bundle list, so the next review depends on the receipt.
        release = renamed(**{PLUGINS: f"{NEW}  SHA-256 {sha(b'renamed')}\n".encode()})
        for source, content in (("receipt", b"released 3"), ("released version", b"released 1"),
                                ("bundle list", b"released 3")):
            with self.subTest(source=source):
                if source == "receipt":
                    self.update(old_release(**{OLD: content}))
                self.put(OLD, content)
                if source == "bundle list":
                    self.put(PLUGINS, f"{OLD}  SHA-256 {sha(content)}\n".encode())
                with undeletable(self.root / OLD):
                    for attempt in range(2):
                        review = plan(self.root, release)
                        self.assertIn(OLD, self.removed(review))
                        local, kept = install(self.root, release, review, self.backup)
                        self.assertEqual(kept, [OLD])
                        self.assertFalse(self.pending())
                        self.assertEqual((self.get(OLD), self.get(NEW)), (content, b"renamed"))
                        for copy in (self.root / META / "transactions" / local.name, local):
                            self.assertEqual((copy / "backup" / OLD).read_bytes(), content)
                        self.assertEqual(receipt(self.root)["version"], release.version)
                        self.assertEqual(receipt(self.root)["files"][OLD], sha(content))
                self.assertEqual(self.update(release).kept, [])
                self.assertFalse((self.root / OLD).exists())
                self.assertNotIn(OLD, receipt(self.root)["files"])
                shutil.rmtree(self.root)
                self.root.mkdir()

    def test_old_file_changed_during_the_update_is_kept(self):
        release = renamed()
        for change in (self.edit, self.make_folder, self.respell, Path.unlink):
            with self.subTest(change=change.__name__):
                self.update(old_release())
                review = plan(self.root, release)
                after_change = {}
                def progress(message):
                    if message == "Removing " + OLD_DOCS[0]:
                        change(self.root / OLD_DOCS[0])
                        after_change.update(self.tree())
                kept = install(self.root, release, review, self.backup, progress=progress).kept
                self.assertEqual(kept, [] if change == Path.unlink else [OLD_DOCS[0]])
                self.assertFalse(self.pending())
                self.assertEqual(self.tree(), {name: data for name, data in after_change.items()
                                               if name not in (OLD, OLD_DOCS[1])})
                again = plan(self.root, release)
                self.assertEqual((again.changes, again.superseded), ([], kept))
                shutil.rmtree(self.root)
                self.root.mkdir()

    def test_no_traversal_or_mutable_library_entries(self):
        for name in ("../outside", "Plugins/../driftos", "driftos-data/driftos/Projects/song",
                     "Presets/Plugins/example", "Plugins/CON", "Plugins/anvil.clap"):
            with self.subTest(name=name), self.assertRaises(Refused):
                package(**{name: b"bad"})

    def test_wrong_checksum(self):
        with self.assertRaises(Refused):
            Package.read(b"not-package", b"0"*64 + b"  driftos-1.2.3-stick.zip", "driftos-1.2.3-stick.zip")

    def test_case_collision(self):
        self.put("Plugins/anvil.clap", b"existing")
        with self.assertRaises(Refused):
            plan(self.root, package())

    @unittest.skipIf(__import__("os").name == "nt", "symlink privileges vary")
    def test_symlink_rejected(self):
        outside = Path(self.tmp.name) / "outside"
        outside.mkdir()
        (self.root / "Plugins").symlink_to(outside, target_is_directory=True)
        with self.assertRaises(Refused):
            plan(self.root, package())
        self.assertEqual(list(outside.iterdir()), [])


class IncludedPackageTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.folder = Path(self.tmp.name) / "included"
        self.folder.mkdir()

    def put(self, version="0.0.7", **changes):
        name, archive, checksums = stick_zip(version, **changes)
        (self.folder / name).write_bytes(archive)
        (self.folder / f"driftos-{version}.sha256").write_bytes(checksums)
        return self.folder / name

    def test_included_package_is_checked_like_a_download(self):
        self.assertIsNone(core.package_in(self.folder / "missing"))
        self.assertIsNone(core.package_in(self.folder))
        archive = self.put()
        with patch("setup_core.INCLUDED", self.folder), patch("setup_core.fetch") as fetch:
            self.assertEqual(core.included(), package("0.0.7"))
        fetch.assert_not_called()
        archive.write_bytes(archive.read_bytes() + b"x")
        with self.assertRaisesRegex(Refused, "checksum"):
            core.package_in(self.folder)
        self.put("0.0.8")
        with self.assertRaisesRegex(Refused, "one DriftOS stick ZIP"):
            core.package_in(self.folder)

    def test_release_list_leaves_out_only_the_identical_included_version(self):
        have = package("0.0.7")
        def release(version, digest=None, extra=()):
            stem = "driftos-" + version
            return {"tag_name": "v" + version, "assets": [
                {"name": stem + "-stick.zip", "digest": digest}, {"name": stem + ".sha256"}, *extra]}
        def listed(*items, **kwargs):
            with patch("setup_core.fetch", return_value=json.dumps(items).encode()):
                return core.releases(**kwargs)
        same = release("0.0.7", "sha256:" + have.digest)
        self.assertEqual(listed(same, release("0.0.6-alpha")), ["v0.0.7", "v0.0.6-alpha"])
        self.assertEqual(listed(same, release("0.0.6-alpha"), have=have), ["v0.0.6-alpha"])
        # A replaced ZIP, or a release GitHub gives no digest for, stays on offer.
        self.assertEqual(listed(release("0.0.7", "sha256:" + "0" * 64), have=have), ["v0.0.7"])
        self.assertEqual(listed(release("0.0.7"), have=have), ["v0.0.7"])
        # The installers and other files are optional. The stick ZIP and its checksum are not.
        self.assertEqual(listed(release("0.0.8", extra=[{"name": "DriftOS-Setup-Windows-x64.exe"}])), ["v0.0.8"])
        incomplete = release("0.0.9")
        incomplete["assets"].pop()
        self.assertEqual(listed(incomplete), [])

    def test_download_accepts_a_checksum_file_that_also_lists_the_installers(self):
        name, archive, checksums = stick_zip("0.0.8")
        checksums += b"0" * 64 + b"  DriftOS-Setup-Windows-x64.exe\n"
        with patch("setup_core.fetch", side_effect=[checksums, archive]):
            self.assertEqual(core.download("v0.0.8").version, "0.0.8")

    def test_the_latest_version_is_the_newest_unless_a_final_one_is_higher(self):
        for tags, latest in ((["v0.0.7"], "v0.0.7"),
                             (["v0.0.8-alpha", "v0.0.7"], "v0.0.8-alpha"),
                             (["v0.0.8", "v0.1.0-experimental"], "v0.0.8"),  # An earlier experiment stays a choice.
                             (["v0.1.1", "v0.2.0"], "v0.2.0"),  # A later fix for an older version.
                             (["v0.0.6-alpha", "v0.0.5-alpha"], "v0.0.6-alpha")):
            self.assertEqual(core.latest(tags), latest)

    def test_version_order(self):
        ordered = ["0.0.6-alpha", "0.0.6-alpha.2", "0.0.6-alpha.10", "0.0.6-experimental", "0.0.6", "v0.0.7-alpha",
                   "0.0.7", "v0.0.10", "0.1.0"]
        self.assertEqual(sorted(reversed(ordered), key=core.version_key), ordered)
        self.assertEqual(core.version_key("v0.0.7"), core.version_key("0.0.7"))


class DriveDiscoveryTests(unittest.TestCase):
    def test_linux_only_writable_external_non_system_volumes(self):
        import drives
        def partition(name, mount, **kwargs):
            return dict(name=name, type="part", fstype="vfat", fsver="FAT32", uuid=name,
                        label=name, mountpoints=[mount], ro=False, **kwargs)
        data = {"blockdevices": [
            {"name": "sda", "type": "disk", "tran": "usb", "children": [
                partition("sda1", "/boot/efi"), partition("sda2", "/media/system-drive")]},
            {"name": "sdb", "type": "disk", "tran": "usb", "children": [
                partition("sdb1", "/media/SP16"), partition("sdb2", "/media/EFI", parttype="c12a7328-f81f-11d2-ba4b-00a0c93ec93b")]},
            {"name": "sdc", "type": "disk", "tran": "sata", "children": [partition("sdc1", "/mnt/internal")]},
            {"name": "sdd", "type": "disk", "tran": "usb", "ro": True, "children": [partition("sdd1", "/media/readonly")]},
        ]}
        with patch("drives.command", return_value=json.dumps(data).encode()), patch("pathlib.Path.is_mount", return_value=True):
            self.assertEqual([d.label for d in drives.linux_drives()], ["sdb1"])


if __name__ == "__main__":
    unittest.main()
