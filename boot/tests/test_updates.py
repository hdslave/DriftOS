#!/usr/bin/env python3
"""What the launcher does with the stick's `updates` folder, with a new stick, and with a stick that is pulled meanwhile.

    boot/build.sh host out/bootmenu && python3 boot/tests/test_updates.py out/bootmenu
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from stick import elf, package, plugin, program, put, tree, write, zipped

MINE = {"PIONEER DJ SAMPLER/Projects/song/project.dat": b"mine", "PIONEER DJ SAMPLER/Samples/kick.wav": b"kick",
        "Plugins/Mine/Other.clap": plugin(b"other"), "data/sp16app/settings.ini": b"ember", "holiday.jpg": b"photo"}


def driftos(version="0.0.8", extra=None, plugins=None, **more):
    """A DriftOS release, as tools/stick-package.py makes it."""
    files = {"autoexec.bin": f"menu {version}", "app/driftos": program(version=version, body=version.encode() * 50),
             "app/app.ini": "exe=driftos\ndata=data\nanimation=vhs\n", "app/LICENSES.txt": "all licences\n",
             "app/MIDI/presets.tsv": f"presets {version}\n",
             "plugins/Kerf.clap": plugin(b"kerf " + version.encode()), "plugins/Fonic.clap": plugin(b"fonic " + version.encode())}
    if plugins is not None:
        files = {k: v for k, v in files.items() if not k.startswith("plugins/")} | plugins
    return package(files | (extra or {}), version=version, launcher=more.pop("launcher", "driftos 1"), **more)


class Updates(unittest.TestCase):
    def setUp(self):
        self.folder = Path(tempfile.mkdtemp(prefix="launcher-updates-"))
        self.addCleanup(shutil.rmtree, self.folder)
        self.stick = self.folder / "stick"
        self.stick.mkdir()
        put(self.stick, MINE)
        write(self.stick / "autoexec.bin", "this menu")

    def run_it(self, answer="", stick=None, pull=None):
        env = dict(os.environ, BM_SESSION=str(self.folder), BOOTMENU_NO_STOCK="1")
        if pull is not None:
            env["BOOTMENU_PULL_AFTER"] = str(pull)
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
        shutil.rmtree(self.stick)
        self.stick.mkdir()
        put(self.stick, driftos())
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
        self.assertTrue(self.exists("data/bootmenu/replaced/app/driftos"))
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
        self.assertFalse((self.folder / "outside.txt").exists())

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
        self.assertEqual(self.content("data/bootmenu/replaced/plugins/Synths/Fonic.clap"), plugin(b"fonic 0.0.8"))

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

    # ---- sticks from before ----
    def test_a_stick_with_driftos_0_0_7(self):
        kerf = plugin(b"kerf 0.0.7")
        old = {"driftos": program(version="0.0.7"), "driftos-data/driftos/Settings/ui.ini": b"mine", "driftos-data/driftos/MIDI/presets.tsv": b"list",
               "driftos-data/driftos-docs/README.md": b"![](pictures/a.png)", "driftos-data/driftos-docs/pictures/a.png": b"png",
               "driftos-data/driftos-docs/PLUGINS.txt": b"Plugins/Kerf.clap  SHA-256 x\nPlugins/Fonic.clap  SHA-256 x\n"
                                                        b"PluginDocs/hdslave Kerf-docs/LICENSE  y\n",
               "driftos-data/driftos-docs/LICENSES/GPL.txt": b"gpl", "Plugins/Kerf.clap": kerf,
               "PluginDocs/hdslave Kerf-docs/README.md": b"manual", "PluginDocs/hdslave Kerf-docs/LICENSE": b"gpl",
               "PluginDocs/Someone else/notes.txt": b"theirs", "PluginDocs/hdslave Kerf-docs/my patches.txt": b"mine"}
        put(self.stick, old)
        self.drop(driftos(old={"plugins/Kerf.clap": [("Kerf.clap", kerf)]}))
        self.good()
        self.assertEqual(self.content("data/driftos/Settings/ui.ini"), b"mine")
        self.assertEqual(self.content("Plugins/Kerf.clap"), plugin(b"kerf 0.0.8"))
        self.assertFalse(self.exists("Plugins/Fonic.clap"))  # the user had removed it
        self.assertFalse(self.exists("driftos-data") or self.exists("driftos"))
        self.assertTrue(self.exists("data/bootmenu/replaced/program"))
        self.assertEqual({k for k in tree(self.stick) if k.startswith("PluginDocs")},
                         {"PluginDocs/Someone else/notes.txt", "PluginDocs/hdslave Kerf-docs/my patches.txt"})
        self.mine()

    def test_settings_in_use_are_never_replaced(self):
        put(self.stick, {"data/driftos/Settings/ui.ini": b"new", "driftos-data/driftos/Settings/ui.ini": b"old",
                         "hdslaveos-sp16-data/hdslaveos-sp16/x": b"older"})
        self.drop(driftos())
        self.good()
        self.assertEqual(self.content("data/driftos/Settings/ui.ini"), b"new")
        self.assertEqual(self.content("driftos-data/driftos/Settings/ui.ini"), b"old")
        self.assertEqual(self.content("hdslaveos-sp16-data/hdslaveos-sp16/x"), b"older")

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
            shutil.rmtree(self.stick)
            self.stick.mkdir()
            put(self.stick, MINE | {"autoexec.bin": b"this menu"})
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
                             "PluginDocs/hdslave Kerf-docs/README.md": b"manual", "driftos-data/driftos-docs/PLUGINS.txt": b"Plugins/Kerf.clap\n"})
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
            self.assertFalse(self.exists("PluginDocs") or self.exists("driftos-data") or self.exists("updates/driftos-0.0.8.zip"), pull)
            self.assertFalse(self.exists("data/bootmenu/update"), pull)
        print("pulled", self.pull_everywhere(prepare, complete, fits), "times during an update")

    def test_pulled_during_a_set_up(self):
        new = driftos()

        def complete(pull):
            self.is_installed(new)
            self.assertFalse(self.exists("package.txt") or self.exists("app") or self.exists("plugins"), pull)
        # MINE has a Plugins folder, and this file system tells it from the ZIP's `plugins`. A stick doesn't.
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
                a, b = (self.stick / path for path in paths)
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


if __name__ == "__main__":
    PROGRAM = str(Path(sys.argv.pop(1)).resolve())
    unittest.main()
