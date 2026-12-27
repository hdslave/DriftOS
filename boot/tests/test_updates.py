#!/usr/bin/env python3
"""What the launcher does with the stick's `updates` folder, with a new stick, and with a stick that is pulled meanwhile.

    boot/build.sh host out/bootmenu && python3 boot/tests/test_updates.py out/bootmenu

As root every test also runs on a real FAT32 stick, where a cut leaves what Linux had written until then: names without
content, and one file under two names. Without root those tests are skipped, and say so.
"""
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile
from hashlib import sha256
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from stick import Fat, kernel, package, plugin, program, put, tree, write, zipped

SOURCES = Path(__file__).resolve().parents[1] / "src"
LAUNCHER = f"driftos {re.search(r'define LAUNCHER_VERSION ([0-9]+)', (SOURCES / 'boot.h').read_text())[1]}"
SAMPLES = "PIONEER DJ SAMPLER/Samples/"
REPLACED = "data/bootmenu/replaced/"
NO_FAT = Fat.why_not()
ONLY = tuple(map(int, os.environ.get("CUT_AT", "").split()))  # one pair, to look into it: "131 4"
SEED = int(os.environ.get("SEED", "0"))
PAIRS = int(os.environ.get("CUTS", "60"))  # how often the power is cut twice. By hand: thousands
# Two files that releases of DriftOS had among their manuals: src/install/manuals.h knows them by their content
MANUAL = b"audio_filter_return_headroom=0\n"
LICENCE = (SOURCES.parents[1] / "third_party/zlib/LICENSE").read_bytes()
MINE = {"PIONEER DJ SAMPLER/Projects/song/project.dat": b"a project", "PIONEER DJ SAMPLER/Samples/kick.wav": b"kick",
        "Plugins/Mine/Other.clap": plugin(b"other"), "data/sp16app/settings.ini": b"ember", "holiday.jpg": b"photo"}


def driftos(version="0.0.8", extra=None, plugins=None, **more):
    """A DriftOS release, as tools/stick-package.py makes it."""
    files = {"autoexec.bin": f"menu {version}", "app/driftos": program(version=version, body=version.encode() * 50),
             "app/app.ini": "exe=driftos\ndata=data\nanimation=vhs\n", "app/LICENSES.txt": "all licences\n",
             "app/MIDI/presets.tsv": f"presets {version}\n",
             "plugins/Kerf.clap": plugin(b"kerf " + version.encode()), "plugins/Fonic.clap": plugin(b"fonic " + version.encode())}
    if plugins is not None:
        files = {k: v for k, v in files.items() if not k.startswith("plugins/")} | plugins
    files |= extra or {}
    return package({path: content for path, content in files.items() if content is not None}, version=version, launcher=more.pop("launcher", LAUNCHER), **more)


class Updates(unittest.TestCase):
    def setUp(self):
        self.folder = Path(tempfile.mkdtemp(prefix="launcher-updates-"))
        self.addCleanup(shutil.rmtree, self.folder)
        self.stick = self.folder / "stick"
        self.stick.mkdir()
        self.insert()
        put(self.stick, MINE | {"autoexec.bin": b"this menu"})

    def insert(self):
        """The class below has a real one."""

    def only(self, files):
        """A stick with these files and no others"""
        for path in self.stick.iterdir():
            shutil.rmtree(path) if path.is_dir() else path.unlink()
        put(self.stick, files)

    def run_it(self, answer="", stick=None, pull=None, syncs=False):
        env = dict(os.environ, BM_SESSION=str(self.folder), BOOTMENU_NO_STOCK="1")
        if pull is not None:
            env["BOOTMENU_PULL_AFTER"] = str(pull)
        if syncs:
            env["BOOTMENU_PULL_SYNCS"] = "1"
        done = subprocess.run([PROGRAM, "install", "--stick", stick or self.stick, *([answer] if answer else [])], env=env,
                              capture_output=True, text=True, check=False)
        self.assertIn(done.returncode, (0, 1, 99) if pull is not None else (0, 1), done.stderr)
        self.log = done.stderr
        self.said = dict(line.split("\t", 1) for line in done.stdout.splitlines())
        self.pulled = done.returncode == 99
        return self.said

    def good(self, *arguments):
        self.assertEqual(self.run_it(*arguments)["problem"], "", self.log)
        return self.said["news"]

    def bad(self, *arguments):
        before = tree(self.stick)
        self.assertNotEqual(self.run_it(*arguments)["problem"], "", self.log)
        self.assertEqual(tree(self.stick), before)
        return self.said["problem"]

    def drop(self, files, name="driftos-0.0.8.zip", stick=None):
        write((stick or self.stick) / "updates" / name, files if isinstance(files, bytes) else zipped(files))

    def unpack(self, files, name="driftos-0.0.8"):
        put(self.stick / "updates" / name, files)

    def content(self, name):
        return (self.stick / name).read_bytes()

    def exists(self, name):
        return (self.stick / name).exists()

    def tops(self):
        return sorted(p.name for p in self.stick.iterdir())

    def mine(self, *but):
        for name, content in MINE.items():
            if name not in but:
                self.assertEqual(self.content(name), content, name)

    def same(self, found, expected):
        """Says which files differ, not all of what is in them."""
        self.assertEqual({k: v[:40] for k, v in found.items() if expected.get(k) != v}, {k: v[:40] for k, v in expected.items() if found.get(k) != v}, self.log)

    def is_installed(self, release):
        """Every file of the release is in its place."""
        for path, content in release.items():
            place = re.sub("^app/", "apps/driftos/", re.sub("^plugins/", "Plugins/", path))
            if path != "package.txt":
                self.assertEqual(self.content(place), content, place)

    # ---- a program's release ----
    def test_a_zip_is_installed_and_then_gone(self):
        self.drop(driftos())
        write(self.stick / "updates/._driftos-0.0.8.zip", b"\0\5\x16\7 what Finder adds")
        write(self.stick / "autoexec.bin", "an older menu")
        self.assertEqual(self.good(), "DriftOS 0.0.8 is installed")
        self.is_installed(driftos())
        self.mine()
        self.assertEqual(list((self.stick / "updates").iterdir()), [])
        self.assertEqual(self.content("data/bootmenu/replaced/autoexec.bin"), b"an older menu")
        self.assertEqual(self.tops(), ["PIONEER DJ SAMPLER", "Plugins", "apps", "autoexec.bin", "data", "holiday.jpg", "updates"])
        self.assertEqual(self.good(), "")

    def test_the_same_zip_sets_up_an_empty_stick(self):
        self.only(driftos())
        write(self.stick / "._app", b"\0\5\x16\7 what Finder adds")
        self.assertEqual(self.good(), "DriftOS 0.0.8 is installed")
        self.is_installed(driftos())
        self.assertEqual(self.tops(), ["Plugins", "apps", "autoexec.bin", "data", "updates"])

    def test_the_updates_folder_is_made(self):
        self.good()
        self.assertTrue(self.exists("updates"))

    def test_an_update_replaces_the_program_and_keeps_what_the_user_added(self):
        self.drop(driftos("0.0.8", {"app/old-part.dat": "old"}))
        self.good()
        write(self.stick / "apps/driftos/MIDI/mine.mid", "mine")
        write(self.stick / "apps/driftos/Plugins/Own.clap", plugin(b"own"))
        new = driftos("0.0.9", old={f"plugins/{n}.clap": [(f"{n}.clap", plugin(f"{n.lower()} 0.0.8".encode()))] for n in ("Kerf", "Fonic")})
        self.drop(new)
        self.assertEqual(self.good(), "DriftOS 0.0.9 is installed")
        self.is_installed(new)
        self.assertEqual(self.content("apps/driftos/MIDI/mine.mid"), b"mine")
        self.assertTrue(self.exists("apps/driftos/Plugins/Own.clap"))
        self.assertFalse(self.exists("apps/driftos/old-part.dat"))
        self.assertTrue(self.exists(REPLACED + "apps/driftos/driftos"))
        self.assertFalse(self.exists("apps/driftos/package 2.txt"))
        self.mine()

    def test_a_folder_that_safari_unpacked(self):
        release = driftos()
        self.unpack(release)
        write(self.stick / "updates/driftos-0.0.8/.DS_Store", "finder")
        write(self.stick / "updates/driftos-0.0.8/app/._driftos", b"\0\5\x16\7")
        self.good()
        self.is_installed(release)
        self.assertEqual(list((self.stick / "updates").iterdir()), [])

    def test_a_zip_that_was_packed_again_as_a_folder(self):
        release = driftos()
        self.drop({"driftos-0.0.8/" + k: v for k, v in release.items()} | {"__MACOSX/driftos-0.0.8/._app": b"x", ".DS_Store": b"x"})
        self.good()
        self.is_installed(release)
        self.unpack(release, "outer/driftos-0.0.8")
        self.good()

    def test_two_releases_at_once(self):
        self.drop(driftos())
        self.drop(package({"Slink.clap": plugin(b"slink"), "LICENSES.txt": "GPL"}, "plugin", "slink", "Slink", "1.2"), "slink-1.2.zip")
        self.assertEqual(self.good(), "2 updates are installed")
        self.assertTrue(self.exists("Plugins/Slink.clap") and self.exists("Plugins/Kerf.clap"))

    # ---- the start menu ----
    def test_only_this_menu_and_no_older_one_replaces_it(self):
        write(self.stick / "autoexec.bin", "this menu")
        for launcher in ("", "driftos 0", "ember16 9"):
            self.drop(driftos(launcher=launcher))
            self.good()
            self.assertEqual(self.content("autoexec.bin"), b"this menu", launcher)

    def test_ember16s_own_zip(self):
        write(self.stick / "autoexec.bin", "this menu")
        write(self.stick / "sp16app-data/settings.json", "earlier settings")
        ember = {"autoexec.bin": b"its menu", "bootmenu.conf": b"default=sp16app\n", "README.txt": b"read me",
                 "apps/sp16app/sp16app": program("EMBER16", "1.0", "x.ember"), "apps/sp16app/app.ini": b"name=EMBER16\nexe=sp16app\n"}
        self.drop(ember, "ember16-1.0.zip")
        write(self.stick / "apps/driftos/driftos", program())
        self.good()
        self.assertEqual(self.content("apps/sp16app/sp16app"), ember["apps/sp16app/sp16app"])
        self.assertEqual(self.content("autoexec.bin"), b"this menu")
        self.assertEqual(self.content("sp16app-data/settings.json"), b"earlier settings")
        self.assertFalse(self.exists("bootmenu.conf") or self.exists("README.txt"))
        self.assertTrue(self.exists("apps/driftos/driftos"))
        self.mine()

    def test_ember16_with_licenses_and_midi_guides(self):
        guides = "PIONEER DJ SAMPLER/MIDI/Guides/"
        extras = {"LICENSES/THIRD_PARTY.md": b"credits", "LICENSES/LICENSE-AGPL-3.0.txt": b"license",
                  guides + "README-GUIDES.txt": b"read me", guides + "LICENSE-midi.guide.txt": b"license",
                  guides + "Maker/Synth.csv": b"factory", guides + "Maker/Other.triggers.csv": b"notes",
                  "bootmenu.conf": b"default=sp16app\n", "autoexec.bin": b"other launcher"}
        own = {"bootmenu.conf": b"default=none\n", "apps/driftos/driftos": program(),
               "data/bootmenu/plugins.txt": b"Plugins/Mine.clap\n", guides + "Maker/Synth.csv": b"mine"}
        put(self.stick, own)
        for send in (self.drop, self.unpack):
            with self.subTest(send=send.__name__):
                app = {"apps/sp16app/sp16app": program("EMBER16", "1.1.3", "x.ember", body=send.__name__.encode()),
                       "apps/sp16app/app.ini": b"name=EMBER16\nrun_from=ram\n"}
                send(app | extras)
                self.assertIn("is installed", self.good())
                for path, content in (app | own).items():
                    self.assertEqual(self.content(path), content, path)
                self.assertEqual(self.content("autoexec.bin"), b"this menu")
                self.assertFalse(self.exists("LICENSES"))
                self.assertEqual(tree(self.stick / guides), {"Maker/Synth.csv": b"mine"})
                self.assertEqual(list((self.stick / "updates").iterdir()), [])
                self.assertEqual(self.good(), "")
                self.mine()

    def test_only_legacy_app_extras_are_skipped(self):
        app = {"apps/sp16app/sp16app": program("EMBER16", "1.1.3", "x.ember")}
        guides = "PIONEER DJ SAMPLER/MIDI/Guides/"
        for path in ("PIONEER DJ SAMPLER/Projects/track.csv", "PIONEER DJ SAMPLER/MIDI/Guides2/other.csv",
                     guides + "Maker/app.bin", guides + "notes.txt", "LICENSES/Other.clap"):
            with self.subTest(path=path):
                self.drop(app | {path: b"extra"})
                self.assertIn("belongs nowhere", self.bad())
        for path in (guides + "Maker/Synth.csv", "LICENSES/THIRD_PARTY.md"):
            with self.subTest(listed=path):
                self.drop(package(app | {path: b"extra"}))
                self.assertIn("belongs nowhere", self.bad())
        self.drop(app | {guides + "Synth.csv": b"one", guides + "SYNTH.CSV": b"two"})
        self.assertIn("two files that are one on a stick", self.bad())

    def test_a_zip_with_several_programs(self):
        ember = {"autoexec.bin": b"its menu", "README-STICK.txt": b"read me"}
        for id_, name in (("sp16app", "EMBER16"), ("sp16app612", "EMBER16 on 6.12"), ("sp16gputest", "GPU test")):
            ember |= {f"apps/{id_}/{id_}": program(name, "1.1", f"x.{id_}"), f"apps/{id_}/app.ini": f"name={name}\nexe={id_}\n".encode(),
                      f"apps/{id_}/splash.bmp": b"BM " + id_.encode(), f"apps/{id_}/splash.png": b"PNG " + id_.encode()}
        write(self.stick / "apps/sp16gputest/results.txt", "mine")
        self.drop(ember, "ember16-1.1.zip")
        self.assertEqual(self.good(), "ember16-1.1 is installed")
        for path, content in ember.items():
            if path.startswith("apps/"):
                self.assertEqual(self.content(path), content)
        self.assertEqual(self.content("apps/sp16gputest/results.txt"), b"mine")
        self.assertEqual(self.content("autoexec.bin"), b"this menu")
        # The same with a list, and one of them broken
        listed = {k: v for k, v in ember.items() if k != "README-STICK.txt"}
        self.drop(package(listed | {"apps/sp16app/new.txt": b"new"}, id_="ember16", name="EMBER16", version="1.2"), "ember16-1.2.zip")
        self.assertEqual(self.good(), "EMBER16 1.2 is installed")
        self.assertEqual(self.content("apps/sp16app/new.txt"), b"new")
        self.drop(ember | {"apps/sp16app612/sp16app612": b"MZ for Windows"}, "ember16-1.3.zip")
        self.assertIn("no program for the SP-16 in apps/sp16app612", self.bad())
        self.mine()

    def test_an_ember16_zip_that_safari_unpacked(self):
        ember = {"apps/sp16app/sp16app": program("EMBER16", "1.0", "x.ember"), "apps/sp16app/app.ini": b"exe=sp16app\n", "README-STICK.txt": b"read me",
                 "autoexec.bin": b"its menu", "bootmenu.conf": b"default=sp16app\n"}
        for folder in ("ember16-1.0", "outer/ember16-1.0"):
            self.unpack(ember | {"apps/.DS_Store": b"x"}, folder)
            self.good()
            self.assertEqual(self.content("apps/sp16app/sp16app"), ember["apps/sp16app/sp16app"])
            self.assertEqual(list((self.stick / "updates").iterdir()), [])
        self.assertEqual(self.content("autoexec.bin"), b"this menu")
        self.assertFalse(self.exists("bootmenu.conf"))

    def test_a_file_that_the_user_changed_is_not_lost(self):
        self.drop(driftos("0.0.8", {"app/old-part.dat": "old", "app/chords.tsv": "shipped"}))
        self.good()
        write(self.stick / "apps/driftos/chords.tsv", "changed by the user")
        write(self.stick / "apps/driftos/MIDI/presets.tsv", "changed too")
        self.drop(driftos("0.0.9"))
        self.good()
        self.assertEqual(self.content("apps/driftos/chords.tsv"), b"changed by the user")  # 0.0.9 has none
        self.assertEqual(self.content("apps/driftos/MIDI/presets.tsv"), b"presets 0.0.9\n")
        self.assertEqual(self.content(REPLACED + "apps/driftos/MIDI/presets.tsv"), b"changed too")
        self.assertFalse(self.exists("apps/driftos/old-part.dat"))

    def test_two_zips_in_one_start_keep_what_both_replaced(self):
        write(self.stick / "Plugins/Slink.clap", plugin(b"slink 1"))
        write(self.stick / "Plugins/Kerf.clap", plugin(b"kerf 1"))
        for name in ("Kerf", "Slink"):
            self.drop(package({f"{name}.clap": plugin(name.encode() + b" 2")}, "plugin", name.lower(), name, "2"), name + ".zip")
        self.assertEqual(self.good(), "2 updates are installed")
        self.assertEqual(self.content(REPLACED + "Plugins/Kerf.clap"), plugin(b"kerf 1"))
        self.assertEqual(self.content(REPLACED + "Plugins/Slink.clap"), plugin(b"slink 1"))
        self.drop(package({"Kerf.clap": plugin(b"kerf 3")}, "plugin", "kerf", "Kerf", "3"), "Kerf.zip")
        self.good()  # the next start: now the space is needed no more
        self.assertEqual({k for k in tree(self.stick) if k.startswith(REPLACED)}, {REPLACED + "Plugins/Kerf.clap"})

    # ---- the kernel that programs share ----
    def test_a_kernel_alone_and_with_programs(self):
        first, second = kernel(), kernel("6.12.2")
        self.drop(first, "kernel-6.12.zip")
        self.assertEqual(self.good(), "kernel-6.12 is installed")
        self.assertEqual({k: v for k, v in tree(self.stick).items() if k.startswith("kernel/")}, first)
        write(self.stick / "kernel/my notes.txt", "mine")
        both = second | {"kernel/COPYING": b"GPL", "apps/sp16app612/sp16app612": program("EMBER16", "2", "x.ember"),
                         "apps/sp16app612/app.ini": b"exe=sp16app612\nkernel=6.12\n"}
        self.drop(both, "ember16-2.zip")
        self.good()
        self.assertEqual({k: v for k, v in tree(self.stick).items() if k.startswith(("kernel/", "apps/"))}, both | {"kernel/my notes.txt": b"mine"})
        self.assertEqual({k[len(REPLACED):]: v for k, v in tree(self.stick).items() if k.startswith(REPLACED + "kernel/")}, first)
        # With a list: beside app/, and as a package of its own
        self.drop(driftos(extra=first))
        self.good()
        self.assertEqual(self.content("kernel/kexec_ram.ko"), first["kernel/kexec_ram.ko"])
        self.drop(package(second, "kernel", "linux", "Linux", "6.12.2"), "linux.zip")
        self.assertEqual(self.good(), "Linux 6.12.2 is installed")
        self.assertEqual(self.content("kernel/zImage-sp16-dtb"), second["kernel/zImage-sp16-dtb"])
        self.unpack(first, "kernel-6.12")
        self.good()
        self.assertEqual(self.content("kernel/kexec_ram.ko"), first["kernel/kexec_ram.ko"])
        self.mine()

    def test_a_kernel_that_is_not_whole(self):
        good, other = kernel(), kernel("6.12.2")
        put(self.stick, good)
        for name, files, said in (
                ("module of another version", other | {"kernel/kexec_ram.ko": good["kernel/kexec_ram.ko"]}, "kernel/kexec_ram.ko is not what its .sha256 says"),
                ("no sum", {k: v for k, v in other.items() if k != "kernel/kexec_ram.ko.sha256"}, "without kernel/kexec_ram.ko.sha256"),
                ("no module", {k: v for k, v in other.items() if "kexec" not in k}, "without kernel/kexec_ram.ko"),
                ("empty sum", other | {"kernel/zImage-sp16-dtb.sha256": b""}, "kernel/zImage-sp16-dtb is not"),
                ("short sum", other | {"kernel/zImage-sp16-dtb.sha256": other["kernel/zImage-sp16-dtb.sha256"][:63]}, "kernel/zImage-sp16-dtb is not"),
                ("long sum", other | {"kernel/zImage-sp16-dtb.sha256": b"0" + other["kernel/zImage-sp16-dtb.sha256"]}, "kernel/zImage-sp16-dtb is not"),
                ("another file", other | {"kernel/more.ko": b"x", "kernel/more.ko.sha256": b"0" * 64}, "kernel/more.ko is not")):
            with self.subTest(name):
                for release in (files, driftos(extra=files), package(files, "kernel", "linux", "Linux", "6")):
                    self.drop(release, "x.zip")
                    self.assertIn(said, self.bad())
        for type_, files in (("plugin", {"Kerf.clap": plugin()}), ("samples", {"samples/a.wav": b"a"})):
            self.drop(package(files | other, type_, "x", "X", "1"), "x.zip")
            self.assertIn("belongs nowhere: kernel/", self.bad("yes"))

    # ---- nothing changes when something is wrong ----
    def test_damaged_and_incomplete_zips(self):
        self.drop(driftos())
        self.good()
        whole = zipped(driftos("0.0.9"))
        middle = len(whole) // 3
        for name, broken in {"cut": whole[: len(whole) // 2], "short": whole[:-30], "empty": b"", "text": b"hello" * 50,
                             "flipped": whole[:middle] + bytes([whole[middle] ^ 1]) + whole[middle + 1:]}.items():
            with self.subTest(name):
                self.drop(broken)
                self.assertIn("driftos-0.0.8.zip", self.bad())
        self.is_installed(driftos())

    def test_a_list_that_does_not_fit_the_files(self):
        release = driftos("0.0.9")
        listed = release["package.txt"].decode()
        cases = {
            "changed": release | {"app/driftos": release["app/driftos"][:-1] + b"?"},
            "missing": {k: v for k, v in release.items() if k != "plugins/Kerf.clap"},
            "unlisted": release | {"app/more.txt": b"?"},
            "unlisted menu": package({"app/driftos": program()}) | {"autoexec.bin": b"?"},
            "no end": release | {"package.txt": listed.replace("end\n", "").encode()},
            "newer": release | {"package.txt": listed.replace("type=app", "type=theme").encode()},
            "other line": release | {"package.txt": listed.replace("\nfile", "\nlink a b c\nfile", 1).encode()},
            "twice": release | {"package.txt": (listed.replace("end\n", "") + re.search("file .*\n", listed)[0].upper().replace("FILE", "file")
                                                + "end\n").encode()},
        }
        for name, files in cases.items():
            for how in (self.drop, self.unpack):
                with self.subTest(name, how=how.__name__):
                    how(files)
                    self.bad()
                    shutil.rmtree(self.stick / "updates")

    def test_files_that_belong_nowhere(self):
        for path in ("../outside.txt", "app/../../outside.txt", "/tmp/outside.txt", "app/..", "app/a\\b", "app/.hidden", "app/nul:",
                     "PIONEER DJ SAMPLER/Projects/x", "data/driftos/settings", "plugins/Kerf/Kerf.clap", "plugins/readme.txt",
                     "Projects/x", "app/package.txt", "app/" + "long/" * 60 + "x"):
            with self.subTest(path):
                self.drop(driftos(extra={path: b"?"}))
                self.bad()
        for id_ in ("..", "a/b", "", "Drift OS", "bootmenu", "x" * 33):
            with self.subTest(id_):
                self.drop(driftos(id_=id_))
                self.bad()
        for path in ("apps/Drift OS/x", "apps/bootmenu/x", "apps/x", "apps/" + "x" * 33 + "/x"):
            with self.subTest(path):
                self.drop(driftos(extra={path: b"?"}))
                self.bad()
        self.drop(driftos(extra={"apps/driftos/driftos": program()}))
        self.assertIn("two programs with the id driftos", self.bad())
        self.assertFalse((self.folder / "outside.txt").exists())

    def test_more_files_than_a_zip_can_count(self):
        """The table's count has 16 bits, so without ZIP64 a ZIP with 65,537 files says that it has one."""
        whole = zipped({f"Kit/{i}.wav": b"" for i in range(65_537)}, zipfile.ZIP_STORED)
        at = whole.rindex(b"PK\1\2")
        at += whole[at:].index(b"PK\6\6")  # Python writes a ZIP64 record. Others leave it out
        size, start = struct.unpack_from("<QQ", whole, at + 40)
        self.drop(whole[:at] + struct.pack("<4sHHHHIIH", b"PK\5\6", 0, 0, 1, 1, size, start, 0), "Kit.zip")
        self.assertIn("too many files", self.bad("yes"))
        one = zipped({"Kit/a.wav": b"a"}, zipfile.ZIP_STORED)
        end = one.rindex(b"PK\5\6")
        size, start = struct.unpack_from("<II", one, end + 12)
        self.drop(one[:end] + b"more" + one[end:end + 12] + struct.pack("<II", size + 4, start) + b"\0\0", "Kit.zip")
        self.assertIn("is damaged", self.bad("yes"))

    def test_names_that_are_one_on_a_stick(self):
        self.drop({"apps/x/x": program("X", "1", "x"), "apps/x/Read me.txt": b"1", "apps/x/READ ME.txt": b"2"}, "x.zip")
        self.assertIn("two files that are one on a stick: apps/x/", self.bad())
        (self.stick / "updates/x.zip").unlink()
        self.drop({"Kit/Kick.wav": b"1", "Kit/KICK.wav": b"2", "Kit/Kick?.wav": b"3", "Kit/Kick*.wav": b"4"}, "Kit.zip")
        self.good("yes")
        self.assertEqual({v for k, v in tree(self.stick / SAMPLES / "Kit").items()}, {b"1", b"2", b"3", b"4"})

    def test_a_folder_that_is_deeper_than_anybody_looks(self):
        deep = "app/" + "d/" * 70
        release = driftos()
        self.unpack(release)
        write(self.stick / "updates/driftos-0.0.8" / deep / "mine.txt", "mine")
        self.bad()

    def test_programs_for_other_machines(self):
        for name, files in {"plug-in": driftos(plugins={"plugins/Kerf.clap": b"\x7fELF\2\1\1 for a Mac"}),
                            "cut plug-in": driftos(plugins={"plugins/Kerf.clap": plugin(b"x" * 900)[:-500]}),
                            "program": driftos(extra={"app/driftos": b"MZ for Windows"}),
                            "no program": package({"app/readme.txt": "x"})}.items():
            with self.subTest(name):
                self.drop(files)
                self.bad()

    def test_things_that_are_no_update(self):
        for name, content, said in (("song.wav", b"x", "Put your sounds in a folder"), ("Kerf.clap", b"x", "belongs in Plugins"),
                                    ("driftos.zip.download", b"x", "did not finish"), ("letter.pdf", b"x", "nothing this menu can install"),
                                    ("docs.zip", zipped({"DriftOS manual.pdf": b"x", "Kerf/README.md": b"x"}), "no package.txt")):
            with self.subTest(name):
                self.drop(content, name)
                self.assertIn(said, self.bad())
                (self.stick / "updates" / name).unlink()
        write(self.stick / "updates/unpacked/apps/driftos/app.ini", "x")
        self.assertIn("no program for the SP-16", self.bad())
        shutil.rmtree(self.stick / "updates/unpacked")
        write(self.stick / "updates/unpacked/driftos/app.ini", "x")
        self.assertIn("Put the ZIP itself", self.bad())
        shutil.rmtree(self.stick / "updates/unpacked")
        (self.stick / "updates/empty folder").mkdir()
        self.good()
        self.assertFalse(self.exists("updates/empty folder"))

    def test_one_bad_zip_does_not_stop_the_next(self):
        self.drop(b"broken", "a.zip")
        self.drop(driftos())
        self.assertIn("a.zip", self.run_it()["problem"])
        self.is_installed(driftos())
        self.assertTrue(self.exists("updates/a.zip"))

    # ---- plug-ins ----
    def test_the_users_versions_stay_and_shipped_ones_follow(self):
        self.drop(driftos())
        self.good()
        mine = plugin(b"kerf that I built")
        write(self.stick / "Plugins/Kerf.clap", mine)
        (self.stick / "Plugins/Synths").mkdir()
        (self.stick / "Plugins/Fonic.clap").rename(self.stick / "Plugins/Synths/Fonic.clap")
        new = driftos("0.0.9", old={"plugins/Fonic.clap": [("Fonic.clap", plugin(b"fonic 0.0.8"))],
                                    "plugins/Kerf.clap": [("Kerf.clap", plugin(b"kerf 0.0.8"))]})
        self.drop(new)
        self.good()
        self.assertEqual(self.content("Plugins/Kerf.clap"), mine)
        self.assertEqual(self.content("Plugins/Synths/Fonic.clap"), new["plugins/Fonic.clap"])
        self.assertFalse(self.exists("Plugins/Fonic.clap"))
        self.assertEqual(self.content(REPLACED + "Plugins/Synths/Fonic.clap"), plugin(b"fonic 0.0.8"))

    def test_a_removed_plug_in_stays_removed(self):
        self.drop(driftos())
        self.good()
        (self.stick / "Plugins/Kerf.clap").unlink()
        self.drop(driftos("0.0.9", {"plugins/New.clap": plugin(b"new")}, old={"plugins/Fonic.clap": [("Fonic.clap", plugin(b"fonic 0.0.8"))]}))
        self.good()
        self.assertFalse(self.exists("Plugins/Kerf.clap"))
        self.assertEqual(self.content("Plugins/Fonic.clap"), plugin(b"fonic 0.0.9"))
        self.assertTrue(self.exists("Plugins/New.clap"))

    def test_a_renamed_plug_in_takes_the_place_of_its_old_name(self):
        write(self.stick / "Plugins/Minitonic.clap", plugin(b"minitonic"))
        self.drop(driftos(old={"plugins/Fonic.clap": [("Minitonic.clap", plugin(b"minitonic"))]}))
        self.good()
        self.assertFalse(self.exists("Plugins/Minitonic.clap"))
        self.assertTrue(self.exists("Plugins/Fonic.clap"))
        write(self.stick / "Plugins/Minitonic.clap", plugin(b"my own"))  # the same name, another file
        self.drop(driftos("0.0.9", old={"plugins/Fonic.clap": [("Minitonic.clap", plugin(b"minitonic"))]}))
        self.good()
        self.assertEqual(self.content("Plugins/Minitonic.clap"), plugin(b"my own"))

    def test_a_plug_in_that_was_cut_off_is_replaced(self):
        write(self.stick / "Plugins/Kerf.clap", plugin(b"x" * 900)[:-500])
        self.drop(driftos())
        self.good()
        self.assertEqual(self.content("Plugins/Kerf.clap"), plugin(b"kerf 0.0.8"))

    def test_a_copy_that_was_barely_started_is_replaced(self):
        whole = plugin(b"kerf 0.0.8" + b"k" * 3000 + b"!")
        for left in (b"", b"\0" * 5000, whole[:1], whole[:2000], whole[:512] + b"\0" * 1000, whole[:-1]):
            write(self.stick / "Plugins/Kerf.clap", left)
            self.drop(driftos(plugins={"plugins/Kerf.clap": whole}))
            self.good()
            self.assertEqual(self.content("Plugins/Kerf.clap"), whole, len(left))
        for mine in (b"my own notes", whole.replace(b"kkk!", b"kkk?"), whole + b"!"):  # not the beginning, and more than all of it
            write(self.stick / "Plugins/Kerf.clap", mine)
            self.drop(driftos(plugins={"plugins/Kerf.clap": whole}))
            self.good()
            self.assertEqual(self.content("Plugins/Kerf.clap"), mine)

    def test_a_plug_in_that_is_a_folder_stays(self):
        """On a Mac a plug-in is a folder. It is the user's, whatever is in it."""
        write(self.stick / "Plugins/Kerf.clap/Contents/Info.plist", "a Mac's")
        write(self.stick / "Plugins/Kerf.clap/Contents/Kerf.clap", plugin(b"kerf 0.0.7"))
        self.drop(driftos(old={"plugins/Kerf.clap": [("Kerf.clap", plugin(b"kerf 0.0.7"))]}))
        self.good()
        self.assertEqual(self.content("Plugins/Kerf.clap/Contents/Info.plist"), b"a Mac's")
        self.assertEqual(self.content("Plugins/Kerf.clap/Contents/Kerf.clap"), plugin(b"kerf 0.0.7"))
        self.assertEqual([p for p in os.listdir(self.stick / "Plugins") if p.startswith("Kerf")], ["Kerf.clap"])
        # A plug-in's own ZIP takes its place, because that is what the user asked for
        self.drop(package({"Kerf.clap": plugin(b"kerf 2")}, "plugin", "kerf", "Kerf", "2"), "Kerf.zip")
        self.good()
        self.assertEqual(self.content("Plugins/Kerf.clap"), plugin(b"kerf 2"))
        self.assertEqual(self.content(REPLACED + "Plugins/Kerf.clap/Contents/Info.plist"), b"a Mac's")

    def test_a_plug_in_that_cannot_be_read(self):
        self.drop(driftos())
        try:
            (self.stick / "Plugins/Kerf.clap").symlink_to("nowhere")
        except OSError:
            self.skipTest("this needs links")
        self.assertIn("Plugins/Kerf.clap cannot be read", self.run_it()["problem"])
        self.assertTrue(self.exists("updates/driftos-0.0.8.zip"))
        self.assertFalse(self.exists("apps/driftos"))

    def test_a_plug_ins_own_zip(self):
        kerf = {"Kerf.clap": plugin(b"kerf 2"), "LICENSES.txt": "GPL"}
        write(self.stick / "Plugins/Synths/Kerf.clap", plugin(b"kerf 1"))
        self.drop(package(kerf, "plugin", "kerf", "Kerf", "2.0"), "Kerf-2.0.zip")
        self.assertEqual(self.good(), "Kerf 2.0 is installed")
        self.assertEqual(self.content("Plugins/Synths/Kerf.clap"), kerf["Kerf.clap"])
        self.assertFalse(self.exists("Plugins/Kerf.clap") or self.exists("LICENSES.txt"))

    def test_a_plug_in_with_a_folder_for_its_data(self):
        for version in ("1", "2"):
            self.drop(package({"Zilla.clap": plugin(version.encode()), "Zilla/voices.dat": version, f"Zilla/{version}.dat": "x"}, "plugin", "zilla",
                              "Zilla", version), "zilla.zip")
            self.good()
            write(self.stick / "Plugins/Zilla/mine.dat", "mine")
        self.assertEqual(self.content("Plugins/Zilla/voices.dat"), b"2")
        self.assertEqual(self.content("Plugins/Zilla/mine.dat"), b"mine")

    def test_a_plug_ins_folder_goes_beside_it_whatever_its_name(self):
        write(self.stick / "Plugins/Synths/Zilla.clap", plugin(b"zilla 1"))
        self.drop(package({"Zilla.clap": plugin(b"zilla 2"), "Zilla voices/a.dat": b"a", "Zilla voices/docs/b.dat": b"b"}, "plugin", "zilla", "Zilla", "2"),
                  "zilla.zip")
        self.good()
        self.assertEqual({k: v for k, v in tree(self.stick / "Plugins").items() if k.startswith("Synths")},
                         {"Synths/Zilla.clap": plugin(b"zilla 2"), "Synths/Zilla voices/a.dat": b"a", "Synths/Zilla voices/docs/b.dat": b"b"})
        self.assertFalse(self.exists("Plugins/Zilla voices"))
        for name, files in {"two folders": {"Zilla.clap": plugin(), "Voices/a.dat": b"a", "Tables/b.dat": b"b"},
                            "a place of the stick": {"Zilla.clap": plugin(), "data/a.dat": b"a"},
                            "samples": {"Zilla.clap": plugin(), "PIONEER DJ SAMPLER/a.dat": b"a"}}.items():
            with self.subTest(name):
                self.drop(package(files, "plugin", "zilla", "Zilla", "3"), "zilla.zip")
                self.assertRegex(self.bad(), "belongs")

    def test_a_plug_in_in_a_folder_of_its_own(self):
        """Plugins/<Folder>/<File>.clap, as some releases without a list have it"""
        release = {"Plugins/Zilla/Zilla.clap": plugin(b"zilla 2"), "Plugins/Zilla/voices.dat": b"2", "Plugins/Zilla/docs/README.md": b"its own", "README.md": b"x"}
        put(self.stick, {"Plugins/Zilla/Zilla.clap": plugin(b"zilla 1"), "Plugins/Zilla/mine.dat": b"mine", "Plugins/Old/Zilla.clap": plugin(b"zilla 0")})
        self.drop(release, "zilla-2.zip")
        self.good()
        self.assertEqual({k: v for k, v in tree(self.stick / "Plugins").items() if "Zilla" in k or "Old" in k},
                         {k[8:]: v for k, v in release.items() if "/" in k} | {"Zilla/mine.dat": b"mine"})

    def test_plug_in_zips_from_before_the_list(self):
        self.drop({"Plugins/Kerf.clap": plugin(b"kerf"), "PluginDocs/hdslave Kerf-docs/README.md": "manual", "LICENSE": "GPL"}, "kerf-1.zip")
        self.assertEqual(self.good(), "kerf-1 is installed")
        self.assertTrue(self.exists("Plugins/Kerf.clap"))
        self.assertFalse(self.exists("PluginDocs"))
        self.drop({"Slink.clap": plugin(b"slink"), "README.md": "manual"}, "slink-1.zip")
        self.good()
        self.assertTrue(self.exists("Plugins/Slink.clap"))

    # ---- sample packs ----
    def test_a_sample_pack_waits_for_a_yes(self):
        pack = {"Kicks/kick 1.wav": b"1", "Kicks/kick 2.wav": b"2", "info.txt": b"by me"}
        self.drop(pack, "My drums.zip")
        self.good()
        self.assertEqual(self.said["samples"], "My drums")
        self.assertFalse(self.exists("PIONEER DJ SAMPLER/Samples/My drums"))
        self.assertEqual(self.good("yes"), "My drums is in Samples now")
        self.assertEqual(self.content("PIONEER DJ SAMPLER/Samples/My drums/Kicks/kick 1.wav"), b"1")
        self.assertFalse(self.exists("updates/My drums.zip"))
        self.mine()

    def test_a_sample_pack_never_replaces_anything(self):
        write(self.stick / "PIONEER DJ SAMPLER/Samples/Drums/kick.wav", "earlier")
        write(self.stick / "updates/Drums/kick.wav", "new")
        self.good("yes")
        self.assertEqual(self.content("PIONEER DJ SAMPLER/Samples/Drums/kick.wav"), b"earlier")
        self.assertEqual(self.content("PIONEER DJ SAMPLER/Samples/Drums 2/kick.wav"), b"new")

    def test_not_now_asks_again_only_when_told_to(self):
        write(self.stick / "updates/Drums/kick.wav", "new")
        self.good("no")
        self.good()
        self.assertEqual(self.said["samples"], "")
        self.assertTrue(self.exists("updates/Drums/kick.wav"))

    def test_a_sample_pack_with_a_list(self):
        self.drop(package({"samples/a.wav": b"a", "LICENSES.txt": b"CC0"}, "samples", "drums", "Good drums", "1"), "gd.zip")
        self.good("yes")
        self.assertEqual(self.content("PIONEER DJ SAMPLER/Samples/Good drums/a.wav"), b"a")

    def test_the_name_of_a_sample_pack_is_only_a_name(self):
        sounds = {k: v for k, v in MINE.items() if k.startswith(SAMPLES)}
        for name, folder in (("Kit/", "Kit_"), ("../Projects", "_._Projects"), ("a/b", "a_b"), ("Kit:1", "Kit_1")):
            self.drop(package({"samples/a.wav": b"a"}, "samples", "kit", name, "1"), "kit.zip")
            self.good("yes")
            sounds |= {f"{SAMPLES}{folder}/a.wav": b"a"}
            self.assertEqual({k: v for k, v in tree(self.stick).items() if k.startswith(SAMPLES)}, sounds)
        self.mine()

    def test_long_names_are_cut_between_letters(self):
        for i in range(4):  # one of them is cut in the middle of a letter, unless somebody looks
            name = "x" * i + "\u00e4\u3042" * 40
            self.drop(package({"samples/a.wav": b"a"}, "samples", "kit", name, "1"), "kit.zip")
            self.good("yes")
            self.assertFalse(self.exists("data/bootmenu/update"))
            self.drop({"a.wav": b"a"}, name[:60] + ".zip")
            self.good("yes")
            write(self.stick / "updates" / ("y" + name[:60]) / "a.wav", b"a")
            self.good("yes")
            self.drop(driftos(name=name, version="\u00e4" * 30))
            self.assertIn("is installed", self.good())
        names = [n for n in os.listdir(self.stick / SAMPLES) if n != "kick.wav"]
        self.assertEqual(len(names), 12)
        for name in names:
            self.assertRegex(name, "^y?x*(\u00e4\u3042)+\u00e4?( [0-9])?$")

    def test_a_pack_that_could_not_be_added_does_not_ask_at_once(self):
        """The menu calls both functions again and again in one start."""
        driver = self.folder / "driver.c"
        driver.write_text("""#include "boot.h"
            #include <stdio.h>
            int main(int count, char** arguments)
            {
                Notes a, b;
                (void) count;
                install_all(arguments[1], 0, 0, &a), puts(a.pack);
                install_samples(arguments[1], 1, 0, &a), puts(a.problem);
                install_all(arguments[1], 0, 0, &b), puts(b.pack);
                install_all(arguments[1], 1, 0, &b), puts(b.pack);
                return 0;
            }""")
        zlib = SOURCES.parents[1] / "third_party/zlib"
        parts = [*(p for p in SOURCES.glob("*.c")), *SOURCES.glob("*/*.c"), *(zlib / f"{n}.c" for n in ("adler32", "crc32", "inffast", "inflate", "inftrees", "uncompr", "zutil"))]
        compiler = os.environ.get("CC", "gcc")
        subprocess.run([compiler, "-std=gnu99", "-D_GNU_SOURCE", "-D_FILE_OFFSET_BITS=64", "-DBM_HOST", "-Dmain=launcher", "-w", "-I", SOURCES, "-isystem", zlib,
                        "-c", *parts], check=True, cwd=self.folder)
        subprocess.run([compiler, "-std=gnu99", "-DBM_HOST", "-I", SOURCES, driver, *self.folder.glob("*.o"), "-o", self.folder / "driver", "-lm", "-ldl",
                        "-lpthread"], check=True)
        broken = zipped({"a.wav": b"sound" * 500}, zipfile.ZIP_STORED).replace(b"soundsound", b"soundSOUND", 1)
        self.drop(broken, "Kit.zip")
        self.drop({"b.wav": b"b"}, "Other.zip")
        said = subprocess.run([self.folder / "driver", self.stick], env=dict(os.environ, BM_SESSION=str(self.folder)), check=True, capture_output=True,
                              text=True).stdout.splitlines()
        self.assertEqual(said, ["Kit", "Kit.zip is damaged.", "Other", "Kit"])

    # ---- sticks from before ----
    def test_a_stick_with_driftos_0_0_7(self):
        kerf = plugin(b"kerf 0.0.7")
        old = {"driftos": program(version="0.0.7"), "driftos-data/driftos/Settings/ui.ini": b"mine", "driftos-data/driftos/MIDI/presets.tsv": b"list",
               "driftos-data/driftos-docs/README.md": MANUAL, "driftos-data/driftos-docs/pictures/a.png": MANUAL,
               "driftos-data/driftos-docs/PLUGINS.txt": b"Plugins/Kerf.clap  SHA-256 x\nPlugins/Fonic.clap  SHA-256 x\n"
                                                        b"PluginDocs/hdslave Kerf-docs/LICENSE  y\n",
               "driftos-data/driftos-docs/LICENSES/GPL.txt": LICENCE, "Plugins/Kerf.clap": kerf,
               "PluginDocs/hdslave Kerf-docs/README.md": MANUAL, "PluginDocs/hdslave Kerf-docs/LICENSE": LICENCE,
               "PluginDocs/Someone else/notes.txt": b"theirs", "PluginDocs/hdslave Kerf-docs/my patches.txt": b"mine"}
        put(self.stick, old)
        self.drop(driftos(old={"plugins/Kerf.clap": [("Kerf.clap", kerf)]}))
        self.good()
        self.assertEqual(self.content("data/driftos/Settings/ui.ini"), b"mine")
        self.assertEqual(self.content("Plugins/Kerf.clap"), plugin(b"kerf 0.0.8"))
        self.assertFalse(self.exists("Plugins/Fonic.clap"))  # the user had removed it
        self.assertFalse(self.exists("driftos"))
        self.assertEqual({k for k in tree(self.stick) if k.startswith("driftos-data")}, {"driftos-data/driftos-docs/PLUGINS.txt"})
        self.assertTrue(self.exists(REPLACED + "driftos"))
        self.assertEqual({k for k in tree(self.stick) if k.startswith("PluginDocs")},
                         {"PluginDocs/Someone else/notes.txt", "PluginDocs/hdslave Kerf-docs/my patches.txt"})
        self.mine()

    def test_documents_of_others_stay(self):
        """A manual goes by its content, not by its name, and only from where DriftOS's releases put it."""
        text = b"![](pictures/a.png) [notes](notes.txt) LICENSE README.md"
        theirs = {"PluginDocs/Zilla-docs/README.md": text, "PluginDocs/Zilla-docs/pictures/a.png": b"png", "PluginDocs/Zilla-docs/notes.txt": b"notes",
                  "PluginDocs/Zilla-docs/LICENSE": b"their licence", "Plugins/Zilla/docs/README.md": text, "Plugins/Zilla/docs/pictures/a.png": b"png",
                  "Plugins/Zilla/docs/LICENSE": LICENCE, "Plugins/Zilla/LICENSE": LICENCE, "PluginDocs/README.md": MANUAL, "driftos-data/driftos-docs/README.md": text,
                  "driftos-data/mine/README.md": MANUAL, "Zilla-docs/README.md": MANUAL}
        put(self.stick, theirs | {"PluginDocs/Zilla-docs/deep/er/manual.pdf": MANUAL, "PluginDocs/hdslave Kerf-docs/x.txt": LICENCE})
        self.drop(driftos())
        self.good()
        self.assertEqual({k: v for k, v in tree(self.stick).items() if "ocs/" in k or "mine/" in k or "Zilla" in k}, theirs)
        self.assertFalse(self.exists("PluginDocs/hdslave Kerf-docs") or self.exists("PluginDocs/Zilla-docs/deep"))

    def test_setting_up_a_stick_keeps_the_users_own_texts(self):
        release = driftos(extra={"README.txt": "how to install\n", "LICENSES.txt": "all licences\n"})
        self.only(release | {"README.txt": b"my shopping list", "app/mine.txt": b"mine", "Notes.txt": b"notes"})
        self.good()
        self.is_installed({k: v for k, v in release.items() if k not in ("README.txt", "LICENSES.txt")})
        self.assertEqual(self.content("README.txt"), b"my shopping list")
        self.assertEqual(self.content("Notes.txt"), b"notes")
        self.assertFalse(self.exists("LICENSES.txt") or self.exists("app") or self.exists("package.txt"))
        self.assertEqual(self.content("apps/driftos/mine.txt"), b"mine")

    def test_settings_in_use_are_never_replaced(self):
        put(self.stick, {"data/driftos/Settings/ui.ini": b"new", "driftos-data/driftos/Settings/ui.ini": b"old",
                         "hdslaveos-sp16-data/hdslaveos-sp16/x": b"older"})
        self.drop(driftos())
        self.good()
        self.assertEqual(self.content("data/driftos/Settings/ui.ini"), b"new")
        self.assertEqual(self.content("driftos-data/driftos/Settings/ui.ini"), b"old")
        self.assertEqual(self.content("hdslaveos-sp16-data/hdslaveos-sp16/x"), b"older")

    def test_a_log_is_no_setting(self):
        put(self.stick, {"data/driftos/driftos.log": b"log", "driftos-data/driftos/Settings/ui.ini": b"mine"})
        self.drop(driftos())
        self.good()
        self.assertEqual(self.content("data/driftos/Settings/ui.ini"), b"mine")
        self.assertEqual(self.content(REPLACED + "data/driftos/driftos.log"), b"log")

    def test_settings_from_the_first_name(self):
        put(self.stick, {"hdslaveos-sp16-data/hdslaveos-sp16/x": b"older"})
        self.drop(driftos())
        self.good()
        self.assertEqual(self.content("data/hdslaveos-sp16/x"), b"older")
        self.assertFalse(self.exists("hdslaveos-sp16-data"))

    def test_a_program_of_somebody_else_named_driftos_stays(self):
        write(self.stick / "driftos", b"notes about drifting")
        self.drop(driftos())
        self.good()
        self.assertEqual(self.content("driftos"), b"notes about drifting")

    # ---- the stick is pulled ----
    def pull_everywhere(self, prepare, complete, fits, answer="", runs=600):
        """Pulls the stick before every single change. At each point a program must start, the user's files must be whole, and the
        next start must finish the update."""
        steps = 0
        for pull in range(runs):
            self.only(MINE | {"autoexec.bin": b"this menu"})
            prepare()
            self.run_it(answer, pull=pull)
            if not self.pulled:
                break
            steps += 1
            self.mine()
            fits(pull)
            self.run_it(answer)
            self.assertEqual(self.said["problem"], "", f"after {pull} changes: {self.log}")
            complete(pull)
            self.mine()
        self.assertFalse(self.pulled)
        self.assertGreater(steps, 10)
        return steps

    def test_pulled_during_an_update(self):
        kerf = plugin(b"kerf 0.0.7")
        new = driftos(old={"plugins/Kerf.clap": [("Kerf.clap", kerf)]})

        def prepare():
            put(self.stick, {"apps/driftos/driftos": program(version="0.0.7"), "apps/driftos/mine.txt": b"mine", "autoexec.bin": b"old menu",
                             "driftos-data/driftos/Settings/ui.ini": b"mine", "Plugins/Kerf.clap": kerf,
                             "PluginDocs/hdslave Kerf-docs/README.md": MANUAL, "driftos-data/driftos-docs/PLUGINS.txt": b"Plugins/Kerf.clap\n"})
            self.drop(new)

        def fits(pull):
            self.assertIn(self.content("autoexec.bin"), (b"old menu", new["autoexec.bin"]), pull)
            # Between two renames the program is in neither place, and the plan that finishes it is there
            self.assertTrue(self.exists("apps/driftos/driftos") or self.exists("data/bootmenu/update/plan.txt"), pull)
            settings = [k for k, v in tree(self.stick).items() if k.endswith("Settings/ui.ini") and v == b"mine"]
            self.assertEqual(len(settings), 1, pull)

        def complete(pull):
            self.is_installed(new)
            self.assertEqual(self.content("apps/driftos/mine.txt"), b"mine", pull)
            self.assertEqual(self.content("data/driftos/Settings/ui.ini"), b"mine", pull)
            self.assertFalse(self.exists("PluginDocs") or self.exists("driftos-data/driftos") or self.exists("updates/driftos-0.0.8.zip"), pull)
            self.assertFalse(self.exists("data/bootmenu/update"), pull)
        print("pulled", self.pull_everywhere(prepare, complete, fits), "times during an update")

    def test_pulled_during_a_set_up(self):
        new = driftos()

        def complete(pull):
            self.is_installed(new)
            self.assertEqual(self.tops(), sorted({"Plugins", "apps", "autoexec.bin", "data", "updates"} | {k.split("/")[0] for k in MINE}), pull)
        # MINE has a Plugins folder, and a file system may tell it from the ZIP's `plugins`. A stick doesn't.
        global MINE
        mine, MINE = MINE, {k: v for k, v in MINE.items() if not k.startswith("Plugins/")}
        try:
            print("pulled", self.pull_everywhere(lambda: put(self.stick, new), complete, lambda _: None), "times during a set-up")
        finally:
            MINE = mine

    def test_pulled_with_a_folder_and_with_samples(self):
        new = driftos()
        self.pull_everywhere(lambda: self.unpack(new), lambda _: self.is_installed(new), lambda _: None)
        sounds = {"Kit/a.wav": b"a" * 5000, "Kit/b.wav": b"b" * 5000}

        def complete(pull):
            found = {k: v for k, v in tree(self.stick).items() if k.startswith("PIONEER DJ SAMPLER/Samples/Kit")}
            if self.said["news"] or pull >= 0:
                self.assertEqual(found, {"PIONEER DJ SAMPLER/Samples/" + k: v for k, v in sounds.items()}, pull)
        self.pull_everywhere(lambda: self.drop(sounds, "Kit.zip"), complete, lambda _: None, "yes")

    def test_pulled_while_it_finishes_an_update(self):
        new = driftos()
        self.drop(new)
        for pull in (28, 3, 2, 1, 2, 0, 1, 3):
            self.run_it(pull=pull)
            self.mine()
        self.good()
        self.is_installed(new)

    def pull_until(self, reached, answer=""):
        """Pulls the stick at the first change where `reached` is true. The stick has to be the same each time."""
        before = tree(self.stick)
        for pull in range(300):
            self.only(before)
            self.run_it(answer, pull=pull)
            self.assertTrue(self.pulled, "it never came to that")
            if reached():
                return
        self.fail("it never ends")

    def plan(self):
        """The steps, each with whether it is done"""
        path = self.stick / "data/bootmenu/update/plan.txt"
        text = path.read_text() if path.exists() else ""
        steps, end, marks = text.partition("\nend\t")
        return [(step.split("\t"), mark == "x") for step, mark in zip(steps.splitlines(), marks.partition("\n")[2])] if end else []

    def done(self, *step):
        return (list(step), True) in [(words[:len(step)], mark) for words, mark in self.plan()]

    def test_what_the_user_does_between_a_pull_and_the_next_start(self):
        old, new = {"apps/driftos/driftos": program(version="0.0.7"), "apps/driftos/mine.txt": b"mine"}, driftos()
        swapped = ("new", "data/bootmenu/update/files/app")

        def on_a_computer(when, change):
            self.only(MINE | {"autoexec.bin": b"this menu"} | old)
            self.drop(new)
            self.pull_until(when)
            change()
        # They clean up: the old version goes
        on_a_computer(lambda: self.done("keep"), lambda: shutil.rmtree(self.stick / REPLACED))
        self.good()
        self.is_installed(new)
        # They put a file beside the program: in the old version, where there is none for the moment, or in the new one
        gone = lambda: self.plan() and not self.done("old") and not self.exists("apps/driftos")  # and the mark is not set yet
        for when in (lambda: bool(self.plan()), gone, lambda: self.done("old"), lambda: self.done(*swapped)):
            on_a_computer(when, lambda: write(self.stick / "apps/driftos/songs/later.txt", "later"))
            self.good()
            self.is_installed(new)
            self.assertIn(b"later", tree(self.stick).values())
            self.assertEqual(self.content("apps/driftos/mine.txt"), b"mine")
        # They put a file there and take away what was unpacked. The old version cannot go back, and still nothing is lost
        new = driftos(plugins={})
        on_a_computer(lambda: self.done("old"), lambda: (shutil.rmtree(self.stick / "data/bootmenu/update/files"),
                                                         write(self.stick / "apps/driftos/songs/later.txt", "later")))
        for version in ("0.0.8", "0.0.9", "0.0.10"):
            self.good()
            self.assertEqual(self.content("apps/driftos/driftos"), driftos(version)["app/driftos"])
            self.assertLessEqual({b"mine", b"later"}, set(tree(self.stick).values()))
            self.drop(driftos("0.0.9" if version == "0.0.8" else "0.0.10", plugins={}))
        # They delete the launcher's folder when the new version has its name and nothing else yet
        on_a_computer(lambda: self.done("old") and self.exists("apps/driftos") and not os.listdir(self.stick / "apps/driftos"),
                      lambda: shutil.rmtree(self.stick / "data/bootmenu/update"))
        self.good()
        self.is_installed(new)
        self.assertEqual(self.content("apps/driftos/mine.txt"), b"mine")
        # They delete the launcher's folder
        on_a_computer(lambda: self.done("old"), lambda: shutil.rmtree(self.stick / "data/bootmenu/update"))
        self.good()
        self.is_installed(new)
        self.assertEqual(self.content("apps/driftos/mine.txt"), b"mine")
        # They want none of it any more, and the new version is half there: the old one comes back
        on_a_computer(lambda: self.done("old"), lambda: (shutil.rmtree(self.stick / "data/bootmenu/update/files"),
                                                         (self.stick / "updates/driftos-0.0.8.zip").unlink()))
        self.assertFalse(self.exists("apps/driftos"))
        self.good()
        self.assertEqual({k: v for k, v in tree(self.stick).items() if k.startswith("apps/")}, old)
        self.assertFalse(self.exists("data/bootmenu/update"))
        # They replace the ZIP by a newer one of the same name
        newer = driftos("0.0.9", old={f"plugins/{n}.clap": [(f"{n}.clap", plugin(f"{n.lower()} 0.0.8".encode()))] for n in ("Kerf", "Fonic")})
        for when in (lambda: bool(self.plan()), lambda: self.done("old"), lambda: self.done("tidy")):
            on_a_computer(when, lambda: self.drop(newer))
            self.good()
            self.good()
            self.is_installed(newer)
            self.assertFalse(self.exists("updates/driftos-0.0.8.zip"))
            self.assertEqual(self.content("apps/driftos/mine.txt"), b"mine")
        self.mine()

    def test_a_damaged_plan_costs_no_file(self):
        """A stick that loses its power can damage what it was writing. The plan is written most often, so there are two."""
        old = {"apps/driftos/driftos": program(version="0.0.7"), "apps/driftos/songs/mine.txt": b"mine"}
        plans = [self.stick / "data/bootmenu" / name for name in ("update/plan.txt", "plan.bak")]

        def damaged(when, *which):
            self.only(MINE | {"autoexec.bin": b"this menu"} | old)
            self.drop(driftos())
            self.pull_until(when)
            for plan in which:
                whole = plan.read_bytes()
                for content in (whole[:-3] + b"\xff\xff\n", whole[:100], b"\0" * len(whole), b"garbage"):
                    plan.write_bytes(content)
                    yield
        for when in (lambda: self.done("old"), lambda: self.done("new"), lambda: self.done("keep")):
            for plan in plans:
                for _ in damaged(when, plan):
                    left = tree(self.stick)
                    self.good()
                    self.is_installed(driftos())
                    self.assertEqual(self.content("apps/driftos/songs/mine.txt"), b"mine")
                    self.assertFalse(self.exists("data/bootmenu/update") or self.exists("data/bootmenu/plan.bak"))
                    self.only(left)
            # Both at once, and no ZIP any more: the program is the old or the new one, and nothing of the user's is gone
            for _ in damaged(when, *plans):
                pass
            package_zip = self.stick / "updates/driftos-0.0.8.zip"
            whole = package_zip.read_bytes()
            package_zip.unlink()
            self.good()
            self.assertIn(self.content("apps/driftos/driftos"), (old["apps/driftos/driftos"], driftos()["app/driftos"]))
            self.assertIn(b"mine", tree(self.stick).values())
            if self.content("apps/driftos/driftos") == old["apps/driftos/driftos"]:
                self.assertEqual(self.content("apps/driftos/songs/mine.txt"), b"mine")
            # The ZIP again, and later ones
            package_zip.write_bytes(whole)
            for version in ("0.0.8", "0.0.9", "0.0.10"):
                self.drop(driftos(version))
                self.good()
                self.assertIn(b"mine", tree(self.stick).values())
                self.assertEqual(self.content("apps/driftos/driftos"), driftos(version)["app/driftos"])
        self.mine()

    def test_a_file_of_the_same_size_is_not_the_one_that_was_installed(self):
        """The texts in a folder without a list have no hash of their own. They count as they were when it was installed."""
        kerf = {"Kerf.clap": plugin(b"kerf 2"), "README.md": b"read me, please", "Kerf-docs/a.txt": b"a"}
        self.unpack(kerf, "Kerf 2")
        self.pull_until(lambda: self.done("tidy"))
        write(self.stick / "updates/Kerf 2/README.md", "my own notes!!!")
        self.assertIn("Kerf 2 is nothing this menu can install", self.run_it()["problem"])
        self.assertEqual({k: v for k, v in tree(self.stick).items() if k.startswith("updates/")}, {"updates/Kerf 2/README.md": b"my own notes!!!"})
        self.assertEqual(self.content("Plugins/Kerf.clap"), kerf["Kerf.clap"])

    def test_a_plan_that_cannot_work_blocks_nothing(self):
        def with_sum(steps):
            return f"{steps}end\t{sha256(steps.encode()).hexdigest()}\n" + "-" * steps.count("\n") + "\n"
        for steps in ("say\tx\nnew\tdata/bootmenu/update/files/app\tapps/driftos\n",
                      "say\tx\nold\tapps/driftos\tdata/bootmenu/replaced/apps/driftos\nnew\tdata/bootmenu/update/files/app\tapps/driftos\n"):
            self.only(MINE | {"autoexec.bin": b"this menu", "apps/driftos/driftos": program(), "apps/driftos/mine.txt": b"mine"})
            write(self.stick / "data/bootmenu/update/plan.txt", with_sum(steps))
            self.good()
            self.assertFalse(self.exists("data/bootmenu/update"))
            self.assertEqual(self.content("apps/driftos/driftos"), program())
            self.assertEqual(self.content("apps/driftos/mine.txt"), b"mine")
            self.drop(driftos("0.0.9"))
            self.assertEqual(self.good(), "DriftOS 0.0.9 is installed")
        self.mine()

    def test_a_plan_that_is_not_all_on_the_drive_never_began(self):
        new = driftos()
        for plan in ("", "say\tDriftOS is installed\nnew\tapps/x\tapps/driftos\n", "delete\tholiday.jpg\nend\n", "delete\tholiday.jpg\nend\t" + "0" * 64 + "\n"):
            self.drop(new)
            write(self.stick / "data/bootmenu/update/plan.txt", plan)
            self.assertIn("installed", self.good())
            self.is_installed(new)
            self.mine()

    def test_a_rename_that_a_drive_did_only_half(self):
        """On FAT the new name can reach the drive before the old one is gone. Then the same file is there twice."""
        new, kerf = driftos(old={"plugins/Kerf.clap": [("Kerf.clap", plugin(b"kerf 0.0.7"))]}), plugin(b"kerf 0.0.7")
        half = set()

        def prepare():
            put(self.stick, {"apps/driftos/driftos": program(version="0.0.7"), "Plugins/Kerf.clap": kerf,
                             "driftos-data/driftos/Settings/ui.ini": b"mine"})
            self.drop(new)

        def twice(pull):
            plan = self.stick / "data/bootmenu/update/plan.txt"
            for line in plan.read_text().splitlines() if plan.is_file() else ():
                what, *paths = line.split("\t")
                if what not in ("old", "new", "over") or not (self.stick / paths[0]).exists() or \
                        (what != "over" and (self.stick / paths[1]).exists()):
                    continue
                a, b = (self.stick / path for path in paths[:2])
                b.parent.mkdir(parents=True, exist_ok=True)
                shutil.copytree(a, b) if a.is_dir() else shutil.copy(a, b)
                half.add(line)
                break

        def complete(pull):
            self.is_installed(new)
            self.assertEqual(self.content("data/driftos/Settings/ui.ini"), b"mine", pull)
            self.assertFalse(self.exists("data/bootmenu/update"), pull)
        self.pull_everywhere(prepare, complete, twice)
        self.assertGreater(len(half), 6, half)

    def test_a_full_stick(self):
        """Wherever the space runs out, the old version stays, and the update goes in once there is room."""
        stick = self.folder / "small"
        stick.mkdir()
        if subprocess.run(["mount", "-t", "tmpfs", "-o", "size=12m", "small", str(stick)], capture_output=True, check=False).returncode:
            self.skipTest("this needs root")
        self.addCleanup(subprocess.run, ["umount", str(stick)], check=True)
        self.stick, old = stick, program(version="0.0.7")
        new = driftos(extra={"app/big.bin": os.urandom(2_500_000)})
        put(stick, MINE | {"autoexec.bin": b"old menu", "apps/driftos/driftos": old})
        self.drop(new)
        said = set()
        for free in (0, 4096, 100_000, 2_000_000, 2_400_000, 4_400_000):
            room = shutil.disk_usage(stick).free
            write(stick / "full", b"f" * (room - free))
            said.add(self.bad())
            (stick / "full").unlink()
            self.assertEqual(self.content("apps/driftos/driftos"), old)
        self.assertTrue(any("needs " in s for s in said), said)
        self.good()
        self.is_installed(new)


@unittest.skipIf(NO_FAT, NO_FAT)
class UpdatesOnFat(Updates):
    """All of the above on a real FAT32 stick, and what only such a stick can show"""
    def insert(self):
        self.fat = Fat(self.folder / "image", self.stick).format().mount()
        self.addCleanup(self.eject)

    def eject(self):
        self.fat.unmount()
        self.assertEqual(self.fat.faults(), [])

    def cut(self, name, pull=None, answer=""):
        """Takes the power away in the middle of a start. The stick that is left goes in next."""
        self.run_it(answer, pull=pull, syncs=True)
        left = self.fat.copy(self.folder / name)
        self.fat.unmount()
        self.fat = left.mount()
        return self.pulled

    def restart(self, image):
        self.fat.unmount()
        self.fat = image.copy(self.folder / "now").mount()

    def cut_twice(self, prepare, whole, complete, answer="", pairs=PAIRS):
        """Cuts the power at any point, and again at any point of the start after that. `whole` has to be true at both,
        and `complete` after one more start."""
        self.only(MINE | {"autoexec.bin": b"this menu"})
        prepare()
        self.fat.unmount()
        first = self.fat.copy(self.folder / "first")
        self.fat = first.copy(self.folder / "now").mount()
        changes = 0
        while self.cut("next", 2 ** changes, answer):  # how many there are
            changes += 1
            self.restart(first)
        points = 2 ** changes
        chance = random.Random(SEED + points)

        def cut_here(one, two):
            """Why it went wrong, or "". None: it was finished before the first cut."""
            self.restart(first)
            if not self.cut("one", one, answer):
                return None
            try:
                self.mine()
                whole()
                self.cut("two", two, answer)
                self.mine()
                whole()
                self.good(answer)
                self.mine()
                complete()
                self.assertFalse(self.exists("data/bootmenu/update"))
                self.fat.unmount()
                faults = self.fat.faults()
                self.fat.mount()
                self.assertEqual(faults, [])
            except (AssertionError, OSError) as error:
                return f"CUT_AT='{one} {two}': {error}"
            return ""
        done = 0
        while done < pairs:
            one, two = ONLY or (chance.randrange(points), int(chance.expovariate(1 / 25)))
            why = cut_here(one, two)
            if why is None:
                points = min(points, one)
                continue
            # Linux writes in any order when another program on this machine calls sync() just then. On the unit
            # runner.sh does not while an update goes on. The same cut again tells the two apart.
            if why:
                print("once more:", why.splitlines()[0][:200])
                self.assertFalse(cut_here(one, two), why)
            done += 1
        return points

    def everywhere(self, content):
        """Where on the stick a file of the user's is, with the name that a half rename adds"""
        return [k for k, v in tree(self.stick).items() if v == content]

    def test_power_cut_twice_during_an_update(self):
        old = driftos("0.0.7", {"app/old-part.dat": "old", "autoexec.bin": "this menu"}, launcher="")
        old_kernel, new_kernel = kernel("6.12.1"), kernel("6.12.2")
        new = driftos("0.0.8", new_kernel | {"app/big.bin": random.Random(1).randbytes(20_000)},
                      old={f"plugins/{n}.clap": [(f"{n}.clap", plugin(f"{n.lower()} 0.0.7".encode()))] for n in ("Kerf", "Fonic")})
        users = {"apps/driftos/mine.txt": b"beside the program", "apps/driftos/MIDI/songs/later.txt": b"in its folders" * 100}
        settings = {"driftos-data/driftos/Settings/ui.ini": b"settings" * 200, "driftos-data/driftos/top.ini": b"at the top of the settings"}

        def prepare():
            put(self.stick, {re.sub("^app/", "apps/driftos/", re.sub("^plugins/", "Plugins/Synths/", k)): v for k, v in old.items() if k != "package.txt"})
            put(self.stick, users | settings | old_kernel | {"apps/driftos/package.txt": old["package.txt"], "PluginDocs/Kerf-docs/README.md": MANUAL})
            self.drop(new)

        def whole():
            files = tree(self.stick)
            for content in (*users.values(), *settings.values()):
                self.assertIn(content, files.values())
            versions = {k: [v for f, v in files.items() if f.endswith("/" + k)] for k in ("driftos", "Kerf.clap", "Fonic.clap")}
            for name, found in versions.items():
                known = [release[k] for release in (old, new) for k in release if k.endswith("/" + name)]
                self.assertTrue(any(v in known for v in found), name)
            self.assertIn(self.content("autoexec.bin"), (b"this menu", new["autoexec.bin"]))
            there = {k: v for k, v in files.items() if k.startswith("kernel/")}
            waits = self.exists("data/bootmenu/update/plan.txt")
            self.assertTrue(waits or there in (old_kernel, new_kernel))
            self.assertTrue(waits or self.content("apps/driftos/driftos") in (old["app/driftos"], new["app/driftos"]))

        def complete():
            expected = {re.sub("^app/", "apps/driftos/", re.sub("^plugins/", "Plugins/Synths/", k)): v for k, v in new.items()
                        if k != "package.txt"} | users | MINE | {"apps/driftos/package.txt": new["package.txt"]}
            expected |= {k.replace("driftos-data", "data"): v for k, v in settings.items()}
            self.same({k: v for k, v in tree(self.stick).items() if not k.startswith("data/bootmenu/")}, expected)
        print("power cut at two of", self.cut_twice(prepare, whole, complete), "points during an update")

    def test_power_cut_twice_during_a_set_up(self):
        new = driftos(extra=kernel() | {"README.txt": "how to"})

        def complete():
            self.is_installed({k: v for k, v in new.items() if k != "README.txt"})
            self.assertEqual(self.tops(), sorted({"Plugins", "apps", "autoexec.bin", "data", "kernel", "updates"} | {k.split("/")[0] for k in MINE}))
        print("power cut at two of", self.cut_twice(lambda: put(self.stick, new), lambda: None, complete, pairs=PAIRS // 2), "points during a set-up")

    def test_power_cut_twice_with_a_folder_and_with_samples(self):
        new = package({"Zilla.clap": plugin(b"zilla 2"), "Zilla/voices.dat": b"2", "README.md": b"x"}, "plugin", "zilla", "Zilla", "2")
        mine = {"Plugins/Zilla/mine.dat": b"my own voice", "Plugins/Zilla/a/b/mine.dat": b"another"}

        def prepare():
            put(self.stick, mine | {"Plugins/Zilla.clap": plugin(b"zilla 1"), "Plugins/Zilla/voices.dat": b"1"})
            self.unpack(new, "Zilla 2")

        def whole():
            for content in mine.values():
                self.assertTrue(self.everywhere(content))

        def complete():
            self.assertEqual({k: v for k, v in tree(self.stick).items() if k.startswith(("Plugins/Zilla", "updates/"))},
                             mine | {"Plugins/Zilla.clap": plugin(b"zilla 2"), "Plugins/Zilla/voices.dat": b"2"})
        self.cut_twice(prepare, whole, complete, pairs=PAIRS // 2)
        sounds = {"Kit/a.wav": b"a" * 5000, "Kit/deeper/b.wav": b"b" * 5000}

        def added():
            self.assertEqual({k: v for k, v in tree(self.stick).items() if k.startswith((SAMPLES + "Kit", "updates/"))}, {SAMPLES + k: v for k, v in sounds.items()})
        self.cut_twice(lambda: self.drop(sounds, "Kit.zip"), lambda: None, added, "yes", PAIRS // 4)
        self.only(MINE)
        self.cut_twice(lambda: self.unpack(sounds, "Kit"), lambda: self.assertTrue(all(map(self.everywhere, sounds.values()))), lambda: self.assertEqual(
            {k: v for k, v in tree(self.stick).items() if k.startswith((SAMPLES + "Kit", "updates/"))}, {SAMPLES + "Kit/" + k: v for k, v in sounds.items()}),
            "yes", PAIRS // 4)

    def test_a_stick_that_was_made_read_only_stays_so(self):
        """EMBER16's USB STOP makes it read-only, so that it can be pulled out."""
        subprocess.run(["mount", "-o", "remount,ro", str(self.stick)], check=True)
        read_only = f" {self.stick} vfat ro,"
        self.assertIn(read_only, Path("/proc/mounts").read_text())
        for _ in range(2):  # nothing to install
            self.good()
            self.assertIn(read_only, Path("/proc/mounts").read_text())
            self.assertNotIn("read-only", self.log)
        subprocess.run(["mount", "-o", "remount,rw", str(self.stick)], check=True)
        self.drop(driftos())
        subprocess.run(["mount", "-o", "remount,ro", str(self.stick)], check=True)
        self.assertEqual(self.good(), "DriftOS 0.0.8 is installed")
        self.is_installed(driftos())
        self.assertNotIn(read_only, Path("/proc/mounts").read_text())
        self.assertIn("the stick was read-only: it is open for writing again", self.log)
        self.assertNotIn("damaged", self.log)
        # The program may do it where its own folder is mounted
        own = self.folder / "root-data"
        own.mkdir()
        subprocess.run(["mount", "--bind", str(self.stick / "data"), str(own)], check=True)
        self.addCleanup(subprocess.run, ["umount", str(own)], check=True)
        self.drop(driftos("0.0.9"))
        subprocess.run(["mount", "-o", "remount,ro", str(own)], check=True)
        self.assertTrue(self.is_closed())
        self.assertEqual(self.good(), "DriftOS 0.0.9 is installed")

    def is_closed(self):
        return f" {self.stick} vfat ro," in Path("/proc/mounts").read_text(encoding="utf-8")

    def another_stick(self, files):
        self.fat.unmount()
        self.fat.format().mount()
        self.only(MINE | {"autoexec.bin": b"this menu"} | files)
        self.drop(driftos())

    def damaged(self, content):
        self.fat.unmount()
        self.fat.damage(content)
        self.fat.mount()

    def repaired(self):
        self.fat.unmount()
        self.fat.repair()
        self.fat.mount()

    def stops(self):
        """What is on the stick, when it is read-only at the end and the menu says why"""
        self.run_it()
        self.assertIn("Repair the stick on a computer", self.said["problem"])
        self.assertTrue(self.is_closed())
        os.sync()  # what was written before the error can still be on its way
        return self.fat.copy(self.folder / "left").image.read_bytes()

    def test_an_update_stops_at_an_error_on_the_stick(self):
        """Linux makes a stick read-only when it finds an error on it. Nothing opens it again, because that can cost more files."""
        kerf, manual = plugin(b"kerf 1" * 500), b"no manual, and longer than a cluster" * 100
        old = {"apps/driftos/driftos": program(version="0.0.7"), "apps/driftos/mine.txt": b"mine"}
        new = driftos()
        # An old plug-in has the error: it is seen before anything is replaced
        self.another_stick({"Plugins/Kerf.clap": kerf} | old)
        self.damaged(kerf)
        left = self.stops()
        self.assertEqual({k: self.content(k) for k in old}, old)
        self.assertTrue(self.exists("updates/driftos-0.0.8.zip"))
        self.assertFalse(self.exists("data/bootmenu/update/plan.txt"))
        self.assertEqual(self.stops(), left)  # not even at the next start
        self.mine()
        self.repaired()
        self.good()
        self.assertEqual(self.content("apps/driftos/driftos"), new["app/driftos"])
        # A document has it, and the update meets it in its last steps: the new program is there, and the rest waits
        self.another_stick({"PluginDocs/Kerf-docs/README.md": manual} | old)
        self.damaged(manual)
        left = self.stops()
        self.assertEqual(self.content("apps/driftos/driftos"), new["app/driftos"])
        self.assertEqual(self.content("apps/driftos/mine.txt"), b"mine")
        self.assertTrue(self.exists("data/bootmenu/update/plan.txt"))
        self.mine()
        self.repaired()
        self.good()
        self.assertEqual(self.content("apps/driftos/mine.txt"), b"mine")
        self.assertFalse(self.exists("data/bootmenu/update") or self.exists("updates/driftos-0.0.8.zip"))

    def test_an_error_that_was_there_before_the_start(self):
        manual = b"a text of somebody, longer than a cluster" * 100
        old = {"apps/driftos/driftos": program(version="0.0.7"), "apps/driftos/mine.txt": b"mine"}
        for when in (None, lambda: self.done("old")):  # with a new ZIP, and with an update that a cut left without a program
            self.another_stick({"Texts/a.txt": manual} | old)
            if when:
                self.pull_until(when)
                self.assertFalse(self.exists("apps/driftos"))
            self.damaged(manual)
            with self.assertRaises(OSError):
                self.content("Texts/a.txt")
            self.assertTrue(self.is_closed())
            self.run_it()
            self.assertIn("Repair the stick on a computer", self.said["problem"])
            self.assertEqual(self.is_closed(), when is None)
            self.assertEqual(self.content("apps/driftos/driftos"), driftos()["app/driftos"] if when else old["apps/driftos/driftos"])
            self.assertEqual(self.content("apps/driftos/mine.txt"), b"mine")
            self.assertEqual(self.exists("updates/driftos-0.0.8.zip"), when is None)
            self.repaired()
            self.good()
            self.is_installed(driftos())

    def test_a_long_name_is_never_there_by_half(self):
        """It has several entries, and they can be in two sectors. With this many every way to divide them is among them."""
        names = {f"A plug-in with a long name {i}.clap" for i in range(1, 17)}
        self.only({"updates/all.zip": zipped(package({name: plugin(name.encode() * 20) for name in names}, "plugin", "all", "All", "1"))})
        self.fat.unmount()
        first = self.fat.copy(self.folder / "first")
        self.fat = first.copy(self.folder / "now").mount()
        for point in range(1000):
            self.restart(first)
            if not self.cut("one", point):
                break
            if self.exists("Plugins"):
                self.assertLessEqual(set(os.listdir(self.stick / "Plugins")), names, point)
        self.assertGreater(point, 100)
        self.assertEqual(set(os.listdir(self.stick / "Plugins")), names)


if __name__ == "__main__":
    PROGRAM = str(Path(sys.argv.pop(1)).resolve())
    unittest.main()
