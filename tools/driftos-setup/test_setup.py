import hashlib
import io
import json
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from collections import namedtuple
from pathlib import Path
import zipfile

import drives
import setup_core as core
from setup_core import CHORD_BANK, Package, Refused, MIDI, META, plan, install, recover, target, sha, receipt, exclusive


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
        backup = install(self.root, second, p, self.backup)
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
        b = install(self.root, p, review, self.backup)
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
