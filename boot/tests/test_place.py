#!/usr/bin/env python3
"""What the launcher does with files that were dropped on the stick, and with a stick that is pulled meanwhile.

    boot/build.sh host out/bootmenu && python3 boot/tests/test_place.py out/bootmenu
"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from stick import drop, elf, plugin, program, tree, write


def release(version, extra=None):
    """A DriftOS ZIP's program folder."""
    return {"driftos": program(version=version, body=version.encode() * 50), "app.ini": "data=driftos-data\n",
            "MIDI/presets.tsv": f"presets {version}\n", "docs/chords.md": "chords\n",
            "plug-ins-to-install/Kerf.clap": plugin(version.encode()), "plug-ins-to-install/list.tsv": version, **(extra or {})}


WORK = ("plug-ins-to-install/list.tsv",)


class Place(unittest.TestCase):
    def setUp(self):
        self.folder = Path(tempfile.mkdtemp(prefix="launcher-place-"))
        self.addCleanup(shutil.rmtree, self.folder)
        self.stick = self.folder / "stick"
        self.stick.mkdir()
        write(self.stick / "Projects/song.txt", "mine")
        write(self.stick / "Plugins/Mine/Other.clap", plugin(b"other"))

    def run_it(self, command="place", stick=None, pull=None):
        env = dict(os.environ, BM_SESSION=str(self.folder), BOOTMENU_NO_STOCK="1")
        if pull is not None:
            env["BOOTMENU_PULL_AFTER"] = str(pull)
        done = subprocess.run([PROGRAM, command, "--stick", stick or self.stick], env=env, capture_output=True, text=True, check=False)
        self.assertIn(done.returncode, (0, 99) if pull is not None else (0,), done.stderr)
        self.log = done.stderr
        return done

    def drop(self, version, extra=None, stick=None):
        drop(stick or self.stick, "driftos-app", release(version, extra), WORK)

    def content(self, name):
        return (self.stick / name).read_bytes()

    def mine(self):
        self.assertEqual(self.content("Projects/song.txt"), b"mine")
        self.assertTrue((self.stick / "Plugins/Mine/Other.clap").exists())

    # ---- programs ----
    def test_first_install(self):
        self.drop("0.0.8")
        write(self.stick / "._driftos-app", b"\0\5\x16\7 what Finder adds")
        self.run_it()
        self.assertEqual(self.content("apps/driftos/driftos"), release("0.0.8")["driftos"])
        self.assertEqual(sorted(os.listdir(self.stick)), ["Plugins", "Projects", "apps"])
        self.assertIn("driftos@stick\tDriftOS\t0.0.8", self.run_it("list").stdout)

    def test_update_replaces_the_version_and_keeps_what_the_user_put_in(self):
        self.drop("0.0.8", {"docs/gone-in-the-next.md": "x"})
        self.run_it()
        write(self.stick / "apps/driftos/my notes.txt", "mine")
        write(self.stick / "apps/driftos/MIDI/presets.tsv", "my own presets")
        self.drop("0.0.9")
        self.run_it()
        self.assertEqual(self.content("apps/driftos/driftos"), release("0.0.9")["driftos"])
        self.assertFalse((self.stick / "apps/driftos/docs/gone-in-the-next.md").exists())
        left = tree(self.stick / "apps/driftos-old")
        self.assertEqual(left, {"my notes.txt": b"mine", "MIDI/presets.tsv": b"my own presets"})
        self.assertEqual(len(self.run_it("list").stdout.splitlines()), 1)  # and the old folder is no program
        self.mine()

    def test_an_update_without_changes_leaves_nothing_behind(self):
        for version in ("0.0.8", "0.0.8", "0.0.9"):
            self.drop(version)
            self.run_it()
            self.assertEqual(os.listdir(self.stick / "apps"), ["driftos"])

    def test_a_copy_that_was_cut_short_keeps_the_version_that_works(self):
        self.drop("0.0.8")
        self.run_it()
        before = tree(self.stick / "apps")
        for damage in ("missing", "short", "changed", "no list", "list cut"):
            with self.subTest(damage):
                self.drop("0.0.9")
                victim = self.stick / "driftos-app/driftos"
                if damage == "missing":
                    victim.unlink()
                elif damage == "short":
                    victim.write_bytes(victim.read_bytes()[:-9])
                elif damage == "changed":
                    victim.write_bytes(victim.read_bytes()[:-1] + b"!")
                elif damage == "no list":
                    (self.stick / "driftos-app/package.txt").unlink()
                else:
                    text = (self.stick / "driftos-app/package.txt").read_text()
                    write(self.stick / "driftos-app/package.txt", text[:len(text) // 2])
                self.run_it()
                self.assertEqual(tree(self.stick / "apps"), before)
                self.assertTrue((self.stick / "driftos-app").exists())
                shutil.rmtree(self.stick / "driftos-app")

    def test_the_program_of_0_0_7_goes_only_when_it_is_that_program(self):
        for old, stays in ((program(version="0.0.7"), False), (program(app_id="someone.else"), True), (b"my file", True)):
            write(self.stick / "driftos", old)
            self.drop("0.0.8")
            self.run_it()
            self.assertEqual((self.stick / "driftos").exists(), stays)

    def test_a_program_dropped_into_apps(self):
        drop(self.stick / "apps", "tuner-app", {"tuner": program("Tuner", app_id="x.tuner"), "app.ini": ""})
        self.run_it()
        self.assertEqual(sorted(os.listdir(self.stick / "apps")), ["tuner"])

    def test_a_folder_without_a_list_is_not_touched(self):
        write(self.stick / "holiday-app/photo.jpg", "x")
        write(self.stick / "sp16app/sp16app", program("Ember16", app_id="ember"))
        before = tree(self.stick)
        self.run_it()
        self.assertEqual(tree(self.stick), before)

    def test_apps_is_a_file(self):
        write(self.stick / "apps", "x")
        self.drop("0.0.8")
        self.run_it()
        self.assertIn("runs from where it is", self.log)
        choice = self.folder / "choice"
        subprocess.run([PROGRAM, "choose", "--stick", self.stick, "--choice", choice, "driftos"], check=True, capture_output=True)
        self.assertIn("/driftos-app/driftos'", choice.read_text())

    def test_a_list_cannot_point_out_of_its_folder(self):
        self.drop("0.0.8", {"extra.md": "x"})
        text = (self.stick / "driftos-app/package.txt").read_text().replace("\textra.md", "\t../Projects/song.txt")
        write(self.stick / "driftos-app/package.txt", text)
        self.run_it()
        self.assertFalse((self.stick / "apps").exists())
        self.mine()

    # ---- plug-ins ----
    def test_a_plugin_and_its_folder(self):
        write(self.stick / "Kerf.clap", plugin())
        write(self.stick / "Kerf/docs/guide.md", "guide")
        write(self.stick / "Kerf/presets/a.kerf", "a")
        self.run_it()
        self.assertEqual(sorted(os.listdir(self.stick / "Plugins")), ["Kerf", "Kerf.clap", "Mine"])
        self.assertEqual(sorted(os.listdir(self.stick)), ["Plugins", "Projects"])
        self.assertEqual(self.content("Plugins/Kerf/docs/guide.md"), b"guide")

    def test_an_updated_plugin_goes_where_the_user_keeps_it_and_the_old_one_is_put_aside(self):
        write(self.stick / "Plugins/Synths/Kerf.clap", plugin(b"one"))
        write(self.stick / "Plugins/Synths/Kerf/presets/mine.kerf", "mine")
        write(self.stick / "Plugins/Synths/Kerf/docs/guide.md", "guide 1")
        for n, body in enumerate((b"two", b"three"), 1):
            write(self.stick / "Kerf.clap", plugin(body))
            write(self.stick / "Kerf/docs/guide.md", f"guide {n + 1}")
            self.run_it()
            self.assertEqual(self.content("Plugins/Synths/Kerf.clap"), plugin(body))
        self.assertEqual(self.content("Plugins/.replaced/Kerf.clap"), plugin(b"two"))  # one version back, not all
        self.assertEqual(self.content("Plugins/Synths/Kerf/presets/mine.kerf"), b"mine")
        self.assertEqual(self.content("Plugins/Synths/Kerf/docs/guide.md"), b"guide 3")
        self.assertFalse((self.stick / "Kerf.clap").exists() or (self.stick / "Kerf").exists())

    def test_a_file_of_the_users_in_the_put_aside_folder_stays(self):
        write(self.stick / "Plugins/.replaced/Kerf.clap", "the user's own")
        write(self.stick / "Plugins/Kerf.clap", plugin(b"one"))
        write(self.stick / "Kerf.clap", plugin(b"two"))
        self.run_it()
        kept = tree(self.stick / "Plugins/.replaced")
        self.assertIn(b"the user's own", kept.values())
        self.assertIn(plugin(b"one"), kept.values())

    def test_the_same_plugin_again(self):
        write(self.stick / "Plugins/Kerf.clap", plugin())
        before = tree(self.stick)
        write(self.stick / "Kerf.clap", plugin())
        self.run_it()
        self.assertEqual(tree(self.stick), before)

    def test_what_is_no_plugin_for_this_unit_stays_where_it_is(self):
        write(self.stick / "Mac.clap/Contents/Info.plist", "x")  # a folder on a Mac
        write(self.stick / "Hard.clap", elf(interpreter=False, hard_float=True))
        write(self.stick / "Text.clap", "x")
        write(self.stick / "Cut.clap", plugin()[:-20])
        before = tree(self.stick)
        self.run_it()
        self.assertEqual(tree(self.stick), before)
        self.assertIn("Cut.clap was not copied completely", self.log)

    def test_a_folder_of_the_users_with_a_plugins_name_stays(self):
        write(self.stick / "Samples.clap", plugin())
        write(self.stick / "Samples/docs/kick.wav", "mine")
        write(self.stick / "Kerf.clap", plugin(b"k"))
        write(self.stick / "Kerf/holiday.jpg", "mine")  # no docs/: not a plug-in's data folder
        self.run_it()
        self.assertEqual(self.content("Samples/docs/kick.wav"), b"mine")
        self.assertEqual(self.content("Kerf/holiday.jpg"), b"mine")
        self.assertTrue((self.stick / "Plugins/Kerf.clap").exists())

    # ---- the stick is pulled ----
    def pulled_everywhere(self, make):
        """Pulls the stick before every change, lets the next start finish, and compares with a start left alone."""
        whole = self.folder / "whole"
        make(whole)
        wanted = {data for data in tree(whole).values()}
        self.run_it(stick=whole)
        end = tree(whole)
        for after in range(400):
            stick = self.folder / f"pulled{after}"
            make(stick)
            done = self.run_it(stick=stick, pull=after)
            now = tree(stick)
            self.assertFalse([p for p in now if p.count(".clap") > 1], after)
            if done.returncode == 0:
                self.assertGreater(after, 3)
                return
            self.keeps(wanted, now, after)
            self.run_it(stick=stick)
            self.assertEqual({k: v for k, v in tree(stick).items() if not k.endswith("list.txt")},
                             {k: v for k, v in end.items() if not k.endswith("list.txt")}, f"pulled after {after} changes")
            shutil.rmtree(stick)
        self.fail("it never ended")

    def keeps(self, wanted, now, after):
        gone = wanted - set(now.values())
        self.assertFalse([data for data in gone if b"mine" in data or b"\x7fELF" in data and data not in self.may_go], after)

    def test_pulled_during_an_update_of_a_program(self):
        old = release("0.0.8", {"docs/a.md": "a"})
        self.may_go = {old["driftos"], old["plug-ins-to-install/Kerf.clap"], program(version="0.0.7")}

        def make(stick):
            write(stick / "Projects/song.txt", "mine")
            write(stick / "driftos", program(version="0.0.7"))
            drop(stick, "apps/driftos", old, WORK)
            write(stick / "apps/driftos/notes.txt", "mine too")
            self.drop("0.0.9", stick=stick)
        self.pulled_everywhere(make)

    def test_pulled_during_an_update_of_a_plugin(self):
        self.may_go = {plugin(b"zero")}

        def make(stick):
            write(stick / "Plugins/Kerf.clap", plugin(b"one"))
            write(stick / "Plugins/Kerf/docs/guide.md", "guide 1")
            write(stick / "Plugins/Kerf/presets/a", "mine")
            write(stick / "Kerf.clap", plugin(b"two"))
            write(stick / "Kerf/docs/guide.md", "guide 2")
            write(stick / "Kerf/docs/more.md", "more")
        self.pulled_everywhere(make)


if __name__ == "__main__":
    PROGRAM = str(Path(sys.argv.pop(1)).resolve())
    unittest.main()
