#!/usr/bin/env python3
"""Draw the pictures that show how to set up a stick (README.md, "Run on the SP-16", and the release pages).

  tools/setup-pictures.py                      the four drawings, .github/screenshots/launcher/setup-*.png
  tools/setup-pictures.py <install> <menu>     also two screens of the launcher, from the .ppm files that its build for a PC
                                               writes to BOOTMENU_FRAMES (boot/README.md, "Test it on a PC")

Needs Pillow. The first version of these pictures is from DriftMix 0.1.0-alpha.
"""
import pathlib
import sys

from PIL import Image, ImageDraw, ImageFont

ROOT = pathlib.Path(__file__).resolve().parents[1]
IMAGES = ROOT / ".github/screenshots/launcher"
W = 1600
INK, TEXT, MUTED, LINE, WASH, WHITE = "#101E32", "#1B2C40", "#486075", "#CCD6DF", "#F2F6F8", "#FFFFFF"
NEW, NEW_WASH, OLD, OLD_WASH = "#006E73", "#DDF1F0", "#AF4516", "#FBEADF"


def font(size, weight="Regular"):
    return ImageFont.truetype(ROOT / f"resources/fonts/Inter-{weight}.subset.ttf", size)


class Sheet:
    def __init__(self, height):
        self.image = Image.new("RGB", (W, height), WHITE)
        self.draw = ImageDraw.Draw(self.image)

    def text(self, x, y, value, size=27, weight="Regular", color=TEXT, anchor="ls"):
        self.draw.text((x, y), value, font=font(size, weight), fill=color, anchor=anchor)

    def box(self, x, y, w, h, fill=WASH, outline=LINE, radius=18, width=3):
        self.draw.rounded_rectangle((x, y, x + w, y + h), radius, fill, outline, width)

    def arrow(self, x, y, end, color=NEW):
        self.draw.line((x, y, end - 22, y), color, 10)
        self.draw.polygon([(end, y), (end - 34, y - 24), (end - 34, y + 24)], color)

    def number(self, x, y, value):
        self.draw.ellipse((x - 27, y - 27, x + 27, y + 27), NEW)
        self.text(x, y + 1, value, 32, "SemiBold", WHITE, "mm")

    def file(self, x, y, color):
        edge = [(x, y), (x + 24, y), (x + 36, y + 12), (x + 36, y + 44), (x, y + 44), (x, y)]
        self.draw.polygon(edge, WHITE, color)
        self.draw.line(edge, color, 4)

    def folder(self, x, y, color):
        self.draw.rounded_rectangle((x - 2, y + 2, x + 20, y + 20), 4, color)
        self.draw.rounded_rectangle((x - 2, y + 10, x + 42, y + 42), 5, color)

    def zip(self, x, y, color):
        self.file(x, y, color)
        for step in range(3):
            self.draw.rectangle((x + 14, y + 6 + step * 12, x + 21, y + 12 + step * 12), color)

    def entry(self, x, y, kind, name, note="", new=False, width=626):
        """One line of a list of files. y is its top; it is 60 high."""
        color = NEW if new else MUTED
        if new:
            self.draw.rounded_rectangle((x - 16, y - 4, x + width, y + 56), 10, NEW_WASH)
        getattr(self, kind)(x, y + 4, color)
        self.text(x + 62, y + 38, name, 29, "SemiBold" if new else "Regular", INK if new else TEXT)
        self.text(x + width - 18, y + 37, note, 23, color=MUTED, anchor="rs")

    def stick(self, x, y, w, h, title):
        """A USB stick, plug on top, as a frame for a list."""
        self.draw.rectangle((x + w / 2 - 74, y, x + w / 2 + 74, y + 54), WHITE, MUTED, 4)
        for hole in (-40, 16):
            self.draw.rectangle((x + w / 2 + hole, y + 18, x + w / 2 + hole + 24, y + 36), LINE)
        self.box(x, y + 52, w, h - 52, WASH, MUTED, 26, 4)
        self.text(x + w / 2, y + 104, title, 29, "SemiBold", INK, "ms")

    def save(self, name):
        self.image.quantize(128, dither=Image.Dither.NONE).convert("RGB").save(IMAGES / f"setup-{name}.png", optimize=True)


def choose():
    s = Sheet(700)
    s.text(60, 70, "What is on your stick?", 38, "SemiBold", INK)
    s.text(960, 70, "What to do with the ZIP", 38, "SemiBold", INK)
    for i, (name, note, color) in enumerate([
            ("Nothing yet", "A new or empty stick, FAT32", NEW),
            ("DriftOS 0.0.7 or earlier", "Its start menu does not know the folder updates", OLD),
            ("EMBER16, or another start menu", "The new launcher starts these programs too", OLD),
            ("The new launcher", "DriftMix brings it too. Its menu has a row “Settings”", NEW)]):
        y = 110 + i * 142
        s.box(60, y, 760, 118)
        s.text(96, y + 53, name, 33, "SemiBold", INK)
        s.text(96, y + 93, note, 24, color=MUTED)
        s.arrow(840, y + 59, 940, color)
    for y, h, fill, color, title, lines in (
            (110, 118, NEW_WASH, NEW, "Unpack it", ["Drag everything in it onto the stick"]),
            (252, 260, OLD_WASH, OLD, "Two things, only once", ["1. The ZIP, unopened, into the folder updates",
                                                               "2. autoexec.bin from the unpacked ZIP",
                                                               "to the top, over the old one"]),
            (536, 118, NEW_WASH, NEW, "Leave it unopened", ["Put it in the folder updates"])):
        s.box(960, y, 580, h, fill, color)
        top = y + h / 2 - 20 * len(lines) + 14
        s.text(1250, top, title, 36, "SemiBold", color, "ms")
        for i, line in enumerate(lines):
            s.text(1250, top + 44 + i * 38, line, 25, anchor="ms")
    s.save("choose")


def new_stick():
    s = Sheet(640)
    s.text(60, 62, "On the computer: the unpacked ZIP", 34, "SemiBold", INK)
    s.box(60, 98, 640, 376, WHITE, MUTED)
    files = [("file", "autoexec.bin", "the launcher"), ("file", "package.txt", "a list for it"),
             ("folder", "app", "DriftOS"), ("folder", "plugins", "its plug-ins")]
    for i, (kind, name, note) in enumerate(files):
        s.entry(104, 130 + i * 84, kind, name, note, True, 576)
    s.text(60, 528, "Select all four and drag them over,")
    s.text(60, 566, "not the folder around them.")
    s.text(60, 608, "Windows can show “autoexec”. Do not rename anything.", 24, color=MUTED)
    s.arrow(726, 286, 836)
    s.stick(860, 20, 700, 600, "The top of the stick")
    for i, (kind, name, _) in enumerate(files):
        s.entry(906, 160 + i * 84, kind, name, "", True)
    s.text(1210, 546, "The first start puts everything in its place.", 24, color=MUTED, anchor="ms")
    s.text(1210, 582, "app and package.txt are gone then.", 24, color=MUTED, anchor="ms")
    s.save("new")


def older_stick():
    s = Sheet(800)
    s.text(60, 62, "On the computer", 34, "SemiBold", INK)
    s.box(60, 130, 640, 120, NEW_WASH, NEW)
    s.number(112, 190, "1")
    s.zip(166, 168, NEW)
    s.text(228, 184, "The DriftOS ZIP", 30, "SemiBold", INK)
    s.text(228, 222, "As it is. Do not unpack this one", 24, color=MUTED)
    s.box(60, 290, 640, 120, NEW_WASH, NEW)
    s.number(112, 350, "2")
    s.file(166, 328, NEW)
    s.text(228, 344, "autoexec.bin", 30, "SemiBold", INK)
    s.text(228, 382, "Only this file, from an unpacked copy", 24, color=MUTED)
    s.text(60, 488, "First copy the whole stick to the computer.", weight="SemiBold", color=INK)
    s.text(60, 526, "That is your backup. Do not format the stick.")
    s.text(60, 596, "Put nothing else from that copy on the stick.", weight="SemiBold", color=INK)
    s.text(60, 634, "On a Mac, “Replace” would delete your Plugins.")
    s.text(60, 704, "Did Safari unpack the ZIP?", weight="SemiBold", color=INK)
    s.text(60, 742, "Then put the folder that it made in updates.")
    s.arrow(726, 190, 836)
    s.arrow(726, 350, 836)
    s.stick(860, 20, 700, 760, "The top of the stick")
    s.entry(906, 162, "folder", "updates", "you make this folder", True)
    s.text(968, 250, "The ZIP goes in here", 24, color=NEW)
    s.entry(906, 322, "file", "autoexec.bin", "Replace: yes", True)
    for i, (kind, name, note) in enumerate([("file", "driftos", "leave it"), ("folder", "driftos-data", "leave it"),
                                            ("folder", "Plugins", "leave it"), ("folder", "Projects, Samples", "leave them")]):
        s.entry(906, 410 + i * 70, kind, name, note)
    s.text(1210, 720, "The first start installs DriftOS, moves your", 24, color=MUTED, anchor="ms")
    s.text(1210, 754, "settings along and empties updates.", 24, color=MUTED, anchor="ms")
    s.save("older")


def changes():
    s = Sheet(860)
    s.stick(40, 20, 700, 820, "Before: DriftOS 0.0.7")
    s.stick(860, 20, 700, 820, "Now: DriftOS 0.0.8")
    for i, row in enumerate([("file", "autoexec.bin", "the old start menu"), ("file", "driftos", "the program itself"),
                             ("folder", "driftos-data", "settings and manuals"), ("folder", "PluginDocs", "more manuals"),
                             ("folder", "Plugins", "plug-ins"), ("folder", "Projects, Samples", "your work")]):
        s.entry(86, 160 + i * 88, *row)
    for i, row in enumerate([("file", "autoexec.bin", "the new launcher", True), ("folder", "apps", "one folder for each program", True),
                             ("folder", "data", "settings", True), ("folder", "updates", "new ZIPs go here", True),
                             ("folder", "Plugins", "updated, and yours stay"), ("folder", "Projects, Samples", "your work stays here"),
                             ("folder", "PIONEER DJ SAMPLER", "what you make next")]):
        s.entry(906, 160 + i * 88, *row)
    s.arrow(764, 430, 836)
    s.text(390, 800, "Updates went over the old files by hand", 25, color=MUTED, anchor="ms")
    s.text(1210, 800, "Updates never replace your own files", 25, color=MUTED, anchor="ms")
    s.save("changes")


def main():
    if len(sys.argv) not in (1, 3):
        raise SystemExit(__doc__)
    for draw in (choose, new_stick, older_stick, changes):
        draw()
    for name, source in zip(("installing", "first-menu"), sys.argv[1:]):
        Image.open(source).convert("RGB").save(IMAGES / f"setup-{name}.png", optimize=True)


if __name__ == "__main__":
    main()
