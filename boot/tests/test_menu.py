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
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from stick import package, program, put, write, zipped


def lzw(pixels, least=2):
    """The pixels of a GIF's frame, compressed."""
    clear, out, held, bits = 1 << least, bytearray(), 0, 0

    def add(code, width):
        nonlocal held, bits
        held |= code << bits
        bits += width
        while bits >= 8:
            out.append(held & 255)
            held >>= 8
            bits -= 8
    codes, width, run = {(i,): i for i in range(clear)}, least + 1, ()
    add(clear, width)
    for pixel in pixels:
        if run + (pixel,) in codes:
            run += (pixel,)
            continue
        add(codes[run], width)
        code = len(codes) + 2
        if code < 4096:
            codes[run + (pixel,)] = code
            width += code == 1 << width
        else:
            add(clear, width)
            codes, width = {(i,): i for i in range(clear)}, least + 1
        run = (pixel,)
    add(codes[run], width)
    add(clear + 1, width)
    if bits:
        out.append(held & 255)
    return bytes([least]) + b"".join(bytes([len(out[i:i + 255])]) + out[i:i + 255] for i in range(0, len(out), 255)) + b"\0"


RED, GREEN, BLUE = (255, 0, 0), (0, 255, 0), (0, 0, 255)


def gif(frames, width=200, height=200, hundredths=10):
    """frames: a colour of RED, GREEN, BLUE for a full frame, or the pixels themselves"""
    data = b"GIF89a" + struct.pack("<HHBBB", width, height, 0x81, 0, 0) + bytes((*RED, *GREEN, *BLUE, 0, 0, 0))
    for frame in frames:
        pixels = [(RED, GREEN, BLUE).index(frame)] * (width * height) if isinstance(frame, tuple) else frame
        data += b"!\xf9\4\0" + struct.pack("<H", hundredths) + b"\0\0," + struct.pack("<HHHHB", 0, 0, width, height, 0) + lzw(pixels)
    return data + b";"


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

    def middles(self):
        """The colour in the middle of each picture, as RED, GREEN, BLUE or None"""
        found = []
        for picture in self.pictures():
            r, g, b = picture[(240 * 800 + 400) * 3:][:3]
            found.append(RED if r > 200 > 60 > g + b else GREEN if g > 200 > 60 > r + b else BLUE if b > 200 > 60 > r + g else None)
        return found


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
        self.assertEqual((self.stick / "data/bootmenu/last").read_text(), "beta@stick\n")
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

    def test_what_ran_last_with_ember16s_menu(self):
        self.add("Alpha")
        self.add("Beta")
        write(self.stick / "bootmenu.last", "beta@stick\n")
        self.assertEqual(self.menu("p")["BM_ID"], "beta")
        self.assertFalse((self.stick / "bootmenu.last").exists())

    def test_a_program_for_another_linux_is_shown_but_not_started(self):
        self.add("Ember")
        self.add("Ember612")
        write(self.stick / "apps/ember612/app.ini", "kernel=6.12\n")
        self.assertEqual(self.menu("dpup")["BM_ID"], "ember")
        (self.stick / "apps/ember/ember").unlink()
        self.assertEqual(self.menu("pdp")["BM_KIND"], "official")

    def test_settings_go_where_the_program_expects_them(self):
        self.add("Alpha")
        write(self.stick / "apps/alpha/app.ini", "")
        self.assertEqual(self.menu()["BM_DATA"], "data/alpha")
        (self.stick / "alpha-data").mkdir()  # EMBER16's release does it like this
        self.assertEqual(self.menu()["BM_DATA"], "alpha-data")
        for value, used in (("other/place", "other/place"), ("../up", "alpha-data"), ("none", "none"), ("/root", "alpha-data")):
            write(self.stick / "apps/alpha/app.ini", f"data={value}\n")
            self.assertEqual(self.menu()["BM_DATA"], used, value)

    def test_an_update_is_installed_before_the_menu_and_started(self):
        put(self.stick, {"updates/tuner.zip": zipped(package({"app/tuner": program("Tuner")}, id_="tuner", name="Tuner", version="2"))})
        self.assertEqual(self.menu()["BM_ID"], "tuner")
        self.assertFalse((self.stick / "updates/tuner.zip").exists())

    def test_something_to_do_opens_the_menu(self):
        self.add("Tuner")
        write(self.stick / "updates/broken.zip", "x")
        self.assertEqual(self.menu("dp")["BM_KIND"], "official")

    def test_sample_packs_are_asked_about_one_by_one(self):
        self.add("Alpha")
        self.add("Beta")
        for pack in ("Drums", "Voices", "Winds"):
            write(self.stick / f"updates/{pack}/a.wav", "x")
        self.assertEqual(self.menu("pbpdp")["BM_ID"], "beta")  # yes, no, yes, down, start
        self.assertEqual(sorted(p.name for p in (self.stick / "PIONEER DJ SAMPLER/Samples").iterdir()), ["Drums", "Winds"])
        self.assertTrue((self.stick / "updates/Voices/a.wav").exists())
        self.assertEqual(self.menu("up")["BM_ID"], "alpha")
        self.assertEqual(self.menu("hpp")["BM_ID"], "alpha")  # HOME asks again
        self.assertTrue((self.stick / "PIONEER DJ SAMPLER/Samples/Voices/a.wav").exists())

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
        env = dict(self.env, BM_EXE=str(exe), BM_NAME="DriftOS", BM_DIR=str(self.folder), BM_ANIMATION="", BM_ICON="",
                   BM_FRAME_RECEIPT="1" if ready is not None else "0", BM_OFFICIAL_EXE="0") | choice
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
        for animation in ("", "vhs", "unknown"):
            with self.subTest(animation):
                self.assertEqual(self.load(ready=1, BM_ANIMATION=animation), "copied")
                self.assertGreater(self.seconds, 0.95)

    def test_an_icon_that_is_damaged(self):
        icon = self.folder / "icon.png"
        head = b"\x89PNG\r\n\x1a\n" + struct.pack(">I4sIIBBBBBI", 13, b"IHDR", 9, 7, 8, 6, 0, 0, 0, 0)
        for name, broken in {"empty": b"", "only its head": head, "no pixels": head + struct.pack(">I4sI", 0, b"IDAT", 0) * 2,
                             "too few": head + struct.pack(">I4s2sI", 2, b"IDAT", b"xx", 0)}.items():
            with self.subTest(name):
                write(icon, broken)
                self.assertEqual(self.load(BM_ICON=str(icon)), "copied")

    def test_a_program_without_room_in_ram_runs_from_the_stick(self):
        self.assertEqual(self.load(to="no/such/folder"), "stick")
        self.assertEqual(self.load(to=""), "stick")

    def test_a_program_that_cannot_be_read(self):
        self.assertEqual(self.load(ready=5, BM_EXE=str(self.folder / "nothing")), "failed")
        self.assertLess(self.seconds, 2)

    def test_a_programs_own_animation(self):
        write(self.folder / "animation.gif", gif([RED, GREEN, BLUE], hundredths=20))
        self.load(ready=1)
        seen = [colour for colour, before in zip(self.middles(), [None, *self.middles()]) if colour and colour != before]
        self.assertEqual(seen[:4], [RED, GREEN, BLUE, RED])  # and from the beginning
        for picture in self.frames.iterdir():
            picture.unlink()
        self.load(ready=0.5, BM_ANIMATION="vhs")  # app.ini chooses
        self.assertNotIn(RED, self.middles())

    def test_the_pixels_of_an_animation(self):
        """Enough different pixels to fill the table of codes, so that it starts again."""
        random, pixels = 1, []
        for _ in range(200 * 200):
            random = random * 48271 % 0x7fffffff
            pixels.append(random >> 8 & 3 if random >> 10 & 3 else 0)
        write(self.folder / "animation.gif", gif([pixels], hundredths=100))
        self.load(ready=0.3)
        colours = [bytes((255, 0, 0)), bytes((0, 255, 0)), bytes((0, 0, 255)), bytes(3)]
        picture = self.pictures()[0]
        for y in range(200):
            row = picture[((140 + y) * 800 + 300) * 3:][:600]
            shown = [min(range(4), key=lambda c: sum(abs(a - b) for a, b in zip(colours[c], row[x * 3:x * 3 + 3]))) for x in range(200)]
            self.assertEqual(shown, pixels[y * 200:][:200], y)

    def test_an_animation_that_cannot_play_shows_the_icon(self):
        good = gif([RED, GREEN])
        for name, broken in {"no GIF": b"no picture", "empty": b"", "only its head": good[:13], "cut in the first frame": good[:60],
                             "too large": gif([RED], 801, 10), "a frame outside": good.replace(b",\0\0\0\0", b",\1\0\0\0"),
                             "too many bytes": good + bytes(4 << 20)}.items():
            with self.subTest(name):
                write(self.folder / "animation.gif", broken)
                self.assertEqual(self.load(ready=0.3), "copied")
                self.assertIn("animation.gif is not shown", self.log)
                self.assertNotIn(RED, self.middles())
        write(self.folder / "animation.gif", good[:-60])  # the second frame is cut: the first one stays
        self.load(ready=0.4)
        self.assertEqual({c for c in self.middles() if c}, {RED})


if __name__ == "__main__":
    PROGRAM = str(Path(sys.argv.pop(1)).resolve())
    unittest.main()
