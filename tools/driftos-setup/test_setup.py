import hashlib
import io
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from collections import namedtuple
from pathlib import Path
import zipfile

import drives
from setup_core import (CHORD_BANK, Package, Refused, MIDI, META, RETIRED, plan, install, recover, retired_files, target,
                        sha, receipt, exclusive)

LIST = Path(__file__).resolve().parent.parent / "retired-plugins.tsv"
OLD, NEW = "Plugins/minitonic.clap", "Plugins/Fonic.clap"
OLD_DOCS = [f"PluginDocs/Minitonic-docs/{name}" for name in ("LICENSES.txt", "README.txt")]
NEW_DOCS = [f"PluginDocs/Fonic-docs/{name}" for name in ("LICENSES.txt", "README.txt")]


def package(version="0.0.6-alpha", **changes):
    elf = b"\x7fELF\x01\x01" + bytes(12) + b"\x28\x00" + bytes(32) + version.encode()
    files = {"driftos": elf, "autoexec.bin": b"b" * 512,
             MIDI: b"default MIDI", "Plugins/Anvil.clap": b"official",
             "driftos-data/driftos-docs/INSTALL.txt": b"docs"}
    files.update(changes)
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as z:
        for k, v in files.items():
            z.writestr(k, v)
    name = f"driftos-{version}-stick.zip"
    return Package.read(buf.getvalue(), f"{sha(buf.getvalue())}  {name}\n".encode(), name)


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

    def tree(self):
        """Every file of the stick except Setup's own records."""
        return {p.relative_to(self.root).as_posix(): p.read_bytes() for p in self.root.rglob("*")
                if p.is_file() and META not in p.parts}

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
        local = install(self.root, release, review, self.backup)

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
        self.put("driftos-data/driftos-docs/PLUGINS.txt", f"{OLD}  SHA-256 {sha(b'released 3')}\n".encode())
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

    def test_invalid_list_is_refused(self):
        digest = sha(b"released 1")
        for label, line in (("preset", f"Presets/Plugins/a.clap\t{NEW}\t1\t{digest}"),
                            ("sample", f"Samples/a.wav\tSamples/b.wav\t1\t{digest}"),
                            ("project", f"driftos-data/driftos/Projects/a\t{NEW}\t1\t{digest}"),
                            ("program", f"driftos\tautoexec.bin\t1\t{digest}"),
                            ("sampler notice", f"driftos-data/driftos-docs/a\tdriftos-data/driftos-docs/b\t1\t{digest}"),
                            ("traversal", f"Plugins/../driftos\t{NEW}\t1\t{digest}"),
                            ("other folder", f"{OLD}\t{NEW_DOCS[0]}\t1\t{digest}"),
                            ("same name", f"{OLD}\tPlugins/MINITONIC.clap\t1\t{digest}"),
                            ("hash", f"{OLD}\t{NEW}\t1\t{digest[1:]}"),
                            ("columns", f"{OLD}\t{NEW}\t{digest}"),
                            ("two replacements", f"{OLD}\t{NEW}\t1\t{digest}\n{OLD}\tPlugins/B.clap\t2\t{digest}")):
            with self.subTest(label=label), self.assertRaises(Refused):
                plan(self.root, renamed(**{RETIRED: line.encode()}))

    def test_old_files_go_last_and_an_interruption_recovers_exactly(self):
        self.update(old_release())
        self.put("driftos-data/driftos/Projects/track", b"music")
        self.put("Presets/Plugins/mine", b"preset")
        before, record = self.tree(), receipt(self.root)
        release = renamed()
        new = [name for name in release.files if before.get(name) != release.files[name]]

        class Unplugged(Exception):
            pass

        def after(count):
            """A drive check that fails once it has run `count` times."""
            calls = iter(range(count))
            def check():
                if next(calls, None) is None:
                    raise Unplugged
            return check

        interrupted = removed = 0
        for count in range(1000):
            try:
                install(self.root, release, plan(self.root, release), self.backup, after(count))
                break
            except Unplugged:
                pass
            now = self.tree()
            if any(name not in now for name in (OLD, *OLD_DOCS)):
                removed += 1
                self.assertEqual({name: now.get(name) for name in new}, {name: release.files[name] for name in new})
            if (self.root / META / "pending.json").exists():
                interrupted += 1
                try:
                    recover(self.root, after(count % 23))
                except Unplugged:  # Recovery itself can be interrupted and repeated.
                    if (self.root / META / "pending.json").exists():
                        recover(self.root)
            self.assertEqual(self.tree(), before)
            self.assertEqual(receipt(self.root), record)
        self.assertGreater(interrupted, len(new))
        self.assertGreaterEqual(removed, 3)
        self.assertFalse(any((self.root / name).exists() for name in (OLD, *OLD_DOCS)))

    def test_old_file_changed_during_the_update_is_kept(self):
        self.update(old_release())
        def edit(message):
            if message == "Removing " + OLD_DOCS[0]:
                self.put(OLD_DOCS[0], b"edited just now")
        release = renamed()
        with self.assertRaisesRegex(Refused, "changed during installation"):
            install(self.root, release, plan(self.root, release), self.backup, progress=edit)
        self.assertEqual(self.get(OLD_DOCS[0]), b"edited just now")
        self.assertEqual(self.get(OLD), b"released 2")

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
