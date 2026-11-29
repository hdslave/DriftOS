#!/usr/bin/env python3
"""Check the contents and input validation of the open-source stick package."""
import hashlib
import os
import pathlib
import re
import struct
import subprocess
import tempfile
import unittest
import zipfile

ROOT = pathlib.Path(os.environ.get("APP_SOURCE_DIR", pathlib.Path(__file__).resolve().parents[3]))
CMAKE = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
NAME, VERSION = re.search(r"^project\((\S+) VERSION (\S+)", CMAKE, re.M).groups()
DISPLAY = re.search(r'^set\(APP_DISPLAY_NAME "([^"]+)"\)$', CMAKE, re.M)[1]
APP_ID = re.search(r'^set\(APP_INFO_ID "([^"]+)"\)$', CMAKE, re.M)[1]
ZIP_NAME = f"{NAME}-{VERSION}-stick.zip"
SUM_NAME = f"{NAME}-{VERSION}.sha256"
DOCS = f"{NAME}-data/{NAME}-docs"


def app_elf(version=VERSION, app_id=APP_ID, machine=40, flags=0x05000200):
    """Create a minimal ARM ELF with the app-info note the package checks."""
    desc = (b"AINF" + struct.pack("<HH", 1, 128) + DISPLAY.encode().ljust(48, b"\0")
            + version.encode().ljust(24, b"\0") + app_id.encode().ljust(40, b"\0")
            + struct.pack("<HHI", 16, 16, 1) + bytes(16 * 16 * 4))
    note = struct.pack("<III", 8, len(desc), 1) + b"APPINFO\0" + desc
    elf = b"\x7fELF" + bytes([1, 1, 1, 0]) + bytes(8)
    elf += struct.pack("<HHIIIIIHHHHHH", 2, machine, 1, 0, 52, 0, flags, 52, 32, 1, 0, 0, 0)
    header = struct.pack("<8I", 4, 84, 0, 0, len(note), len(note), 4, 4)
    return elf + header + note


class PackageTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = pathlib.Path(temp.name)
        self.app = self.root / "app"
        self.output = self.root / "package"
        self.env = {**os.environ, "PACKAGE_DIR": str(self.output), "SOURCE_DATE_EPOCH": "1767225600"}

    def package(self, app):
        self.app.write_bytes(app)
        return subprocess.run(["bash", str(ROOT / "scripts/stick-package.sh"), str(self.app)],
                              env=self.env, capture_output=True, text=True)

    def test_contents_and_reproducibility(self):
        # Old local plug-in configuration must never add vendor binaries to the official ZIP.
        plugin_dir = self.root / "plugins"
        plugin_dir.mkdir()
        with zipfile.ZipFile(plugin_dir / "vendor.zip", "w") as z:
            z.writestr("Plugins/vendor.clap", b"vendor binary")
        self.env["PLUGINS_FROM"] = str(plugin_dir)
        app = app_elf()
        result = self.package(app)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual({p.name for p in self.output.iterdir()}, {NAME, ZIP_NAME, SUM_NAME})
        expected = {
            "LICENSE": "LICENSE",
            "LICENSING.md": "LICENSING.md",
            "THIRD_PARTY.md": "THIRD_PARTY.md",
            "licenses/CLAP-LICENSE.txt": "third_party/clap/LICENSE",
            "licenses/ZLIB-LICENSE.txt": "third_party/zlib/LICENSE",
            "licenses/FDLIBM-LICENSE.txt": "licenses/FDLIBM-LICENSE.txt",
            "licenses/DEJAVU-LICENSE.txt": "resources/fonts/DEJAVU-LICENSE.txt",
            "licenses/INTER-LICENSE.txt": "resources/fonts/INTER-LICENSE.txt",
            "licenses/JETBRAINSMONO-LICENSE.txt": "resources/fonts/JETBRAINSMONO-LICENSE.txt",
        }
        with zipfile.ZipFile(self.output / ZIP_NAME) as z:
            self.assertCountEqual(z.namelist(), [NAME, f"{DOCS}/INSTALL.txt", *(f"{DOCS}/{p}" for p in expected)])
            self.assertEqual(z.read(NAME), app)
            self.assertEqual((z.getinfo(NAME).external_attr >> 16) & 0o777, 0o755)
            install = z.read(f"{DOCS}/INSTALL.txt").decode()
            self.assertIn(f"{DISPLAY} {VERSION}", install)
            self.assertIn(f"/releases/tag/v{VERSION}", install)
            for relative, source in expected.items():
                self.assertEqual(z.read(f"{DOCS}/{relative}"), (ROOT / source).read_bytes())
        self.assertEqual((self.output / NAME).read_bytes(), app)
        sums = (self.output / SUM_NAME).read_text().splitlines()
        self.assertEqual(sums, [
            f"{hashlib.sha256((self.output / item).read_bytes()).hexdigest()}  {item}"
            for item in (NAME, ZIP_NAME)
        ])
        first = (self.output / ZIP_NAME).read_bytes()
        self.assertEqual(self.package(app).returncode, 0)
        self.assertEqual((self.output / ZIP_NAME).read_bytes(), first)

    def test_rejects_wrong_executable(self):
        for label, app, message in [
            ("malformed", b"not ELF", "not an ELF file"),
            ("desktop", app_elf(machine=62), "not 32-bit little-endian ARM"),
            ("hard-float", app_elf(flags=0x05000400), "soft-float"),
            ("wrong version", app_elf(version="0.0.0"), "app-info says"),
            ("wrong identity", app_elf(app_id="org.freesp16.app"), "app-info says"),
        ]:
            with self.subTest(label=label):
                result = self.package(app)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(message, result.stderr)
                self.assertFalse(self.output.exists())


if __name__ == "__main__":
    unittest.main()
