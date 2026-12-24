#!/usr/bin/env python3
"""Which program starts, and what the screen shows until it does.

    boot/build.sh host out/bootmenu && python3 boot/tests/test_menu.py out/bootmenu
"""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from stick import program, write


def png(width, height, colour):
    """A picture with one colour for each 100 lines."""
    rows = b"".join(b"\0" + bytes(colour(y)) * width for y in range(height))
    chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


class Case(unittest.TestCase):
    def setUp(self):
        self.folder = Path(tempfile.mkdtemp(prefix="launcher-menu-"))
        self.addCleanup(shutil.rmtree, self.folder)
        self.stick, self.frames = self.folder / "stick", self.folder / "frames"
        self.stick.mkdir()
        self.frames.mkdir()
        self.env = dict(os.environ, BM_SESSION=str(self.folder), BOOTMENU_FRAMES=str(self.frames))

    def pictures(self):
        return [p.read_bytes()[15:] for p in sorted(self.frames.glob("*.ppm"))]


class Menu(Case):
    def menu(self, keys="", *more, **env):
        choice = self.folder / "choice"
        done = subprocess.run([PROGRAM, "menu", "--stick", self.stick, "--choice", choice, *more], capture_output=True, text=True,
                              env=dict(self.env, BOOTMENU_KEYS=keys, **env), check=False, timeout=30)
        self.assertEqual(done.returncode, 0, done.stderr)
        return dict(line.split("=", 1) for line in choice.read_text().replace("'", "").splitlines() if "=" in line)

    def add(self, name, **more):
        write(self.stick / "apps" / name.lower() / name.lower(), program(name, app_id=f"x.{name}", **more))

    def test_one_program_starts_at_once_and_mode_opens_the_menu(self):
        self.add("Tuner")
        self.assertEqual(self.menu()["BM_ID"], "tuner")
        self.assertEqual(len(self.pictures()), 1)
        self.assertEqual(self.menu("d ", BOOTMENU_MODE="1")["BM_KIND"], "official")

    def test_two_programs_open_the_menu_at_the_one_that_ran_last(self):
        self.add("Alpha")
        self.add("Beta")
        self.assertEqual(self.menu("dp")["BM_ID"], "beta")
        self.assertEqual(self.menu("p")["BM_ID"], "beta")
        write(self.stick / "bootmenu.conf", "default=alpha\ntimeout=1\n")
        begun = time.time()
        self.assertEqual(self.menu("")["BM_ID"], "alpha")
        self.assertLess(time.time() - begun, 5)

    def test_back_twice_starts_the_units_own_software_and_once_does_not(self):
        self.add("Alpha")
        self.add("Beta")
        self.assertEqual(self.menu("bb")["BM_KIND"], "official")
        self.assertEqual(self.menu("bup")["BM_ID"], "beta")

    def test_home_finds_a_program_that_came_later(self):
        self.add("Beta")
        self.add("Gamma")
        self.assertEqual(self.menu("dp")["BM_ID"], "gamma")
        self.add("Alpha")
        self.assertEqual(self.menu("huuup")["BM_ID"], "alpha")

    def test_an_empty_stick_offers_the_units_own_software(self):
        self.assertEqual(self.menu("dp")["BM_KIND"], "official")

    def test_many_programs_and_long_names(self):
        for i in range(20):
            self.add(f"Program{i:02}", version="1.2.3.4567890123456")
        write(self.stick / "apps/program03/app.ini", "name=" + "Very long name " * 8 + "\ndescription=" + "words " * 40)
        self.assertEqual(self.menu("d" * 30 + "u" * 5 + "p")["BM_ID"], "program16")

    def test_what_a_program_says_about_itself_cannot_run_as_a_command(self):
        self.add("Evil")
        write(self.stick / "apps/evil/app.ini", "name=a'; touch /tmp/launcher-was-here; '\nargs=$(touch /tmp/launcher-was-here)\n")
        self.menu()
        choice = self.folder / "choice"
        shown = subprocess.run(["sh", "-c", f'. "{choice}"; printf "%s|%s" "$BM_NAME" "$BM_ARGS"'], capture_output=True, text=True,
                               check=True).stdout
        self.assertEqual(shown, "a'; touch /tmp/launcher-was-here; '|$(touch /tmp/launcher-was-here)")
        self.assertFalse(Path("/tmp/launcher-was-here").exists())


class Load(Case):
    def load(self, ready=None, to="copy", **choice):
        exe = self.folder / "program"
        if not exe.exists():
            write(exe, program(body=os.urandom(3_000_000)))
        meet = self.folder / "meet"
        shutil.rmtree(meet, ignore_errors=True)
        meet.mkdir()
        env = dict(self.env, BM_EXE=str(exe), BM_NAME="DriftOS", BM_DIR=str(self.folder), BM_ANIMATION="icon", BM_ICON="",
                   BM_FRAME_RECEIPT="1" if ready is not None else "0", BM_ANIMATION_FRAMES="0", BM_OFFICIAL_EXE="0") | choice
        if ready is not None:
            threading.Timer(ready, lambda: write(meet / "ready", "")).start()
        begun = time.time()
        done = subprocess.run([PROGRAM, "load", self.folder / to if to else "", meet], env=env, capture_output=True, text=True,
                              check=False, timeout=30)
        self.seconds = time.time() - begun
        self.log = done.stderr
        return done.stdout.strip()

    def test_it_copies_and_ends_when_the_program_reports_no_picture(self):
        self.assertEqual(self.load(), "copied")
        self.assertEqual((self.folder / "copy").read_bytes(), (self.folder / "program").read_bytes())
        self.assertLess(self.seconds, 2)

    def test_it_stays_until_the_first_picture(self):
        for animation in ("icon", "vhs", "none"):
            with self.subTest(animation):
                self.assertEqual(self.load(ready=1, BM_ANIMATION=animation), "copied")
                self.assertGreater(self.seconds, 0.95)

    def test_a_program_without_room_in_ram_runs_from_the_stick(self):
        self.assertEqual(self.load(to="no/such/folder"), "stick")
        self.assertEqual(self.load(to=""), "stick")

    def test_a_program_that_cannot_be_read(self):
        self.assertEqual(self.load(ready=5, BM_EXE=str(self.folder / "nothing")), "failed")
        self.assertLess(self.seconds, 2)

    def test_a_programs_own_pictures(self):
        write(self.folder / "own.png", png(200, 200, lambda y: (255, 0, 0) if y < 100 else (0, 0, 255)))
        self.load(ready=1, BM_ANIMATION="own.png", BM_ANIMATION_FRAMES="2")
        middles = {p[(200 * 800 + 400) * 3:][:3] for p in self.pictures()}
        self.assertTrue({p for p in middles if p[0] > 200} and {p for p in middles if p[2] > 200}, middles)
        for broken in (b"no picture", png(200, 200, lambda y: (9, 9, 9))[:80]):
            write(self.folder / "own.png", broken)
            self.assertEqual(self.load(BM_ANIMATION="own.png"), "copied")
            self.assertIn("no picture this launcher can show", self.log)


if __name__ == "__main__":
    PROGRAM = str(Path(sys.argv.pop(1)).resolve())
    unittest.main()
