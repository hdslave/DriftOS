#!/usr/bin/env python3
"""Check reproducibility, contents, and input validation of the stick package."""
import hashlib
import io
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


def app_elf(version=VERSION, app_id=APP_ID, machine=40, flags=0x05000200, elf_type=2):
    """Create a minimal ARM ELF with the app-info note the package checks."""
    desc = (b"AINF" + struct.pack("<HH", 1, 128) + DISPLAY.encode().ljust(48, b"\0")
            + version.encode().ljust(24, b"\0") + app_id.encode().ljust(40, b"\0")
            + struct.pack("<HHI", 16, 16, 1) + bytes(16 * 16 * 4))
    note = struct.pack("<III", 8, len(desc), 1) + b"APPINFO\0" + desc
    elf = b"\x7fELF" + bytes([1, 1, 1, 0]) + bytes(8)
    elf += struct.pack("<HHIIIIIHHHHHH", elf_type, machine, 1, 0, 52, 0, flags, 52, 32, 1, 0, 0, 0)
    header = struct.pack("<8I", 4, 84, 0, 0, len(note), len(note), 4, 4)
    return elf + header + note


class PackageTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = pathlib.Path(temp.name)
        self.app = self.root / "app"
        self.output = self.root / "package"
        self.pins = self.root / "pins.tsv"
        self.asset = self.root / "test-release.zip"
        self.clap = app_elf(elf_type=3)
        self.license_path = "Plugins/Test-docs/licenses/LICENSE-hdslave-plugin.txt"
        self.license_text = (ROOT / "LICENSE-hdslave-plugins.txt").read_bytes()
        self.env = {**os.environ, "PACKAGE_DIR": str(self.output), "SOURCE_DATE_EPOCH": "1767225600",
                    "PLUGINS_FROM": str(self.root), "PINS": str(self.pins), "OFFLINE": "1"}
        self.set_release()

    def set_release(self, extra=(), license=True):
        contents = [("Plugins/Test.clap", self.clap), ("Plugins/Test-docs/README.md", b"Plug-in instructions")]
        if license:
            contents.append((self.license_path, self.license_text))
        with io.BytesIO() as stream:
            with zipfile.ZipFile(stream, "w") as archive:
                for name, data in [*contents, *extra]:
                    archive.writestr(name, data)
            body = stream.getvalue()
        self.asset.write_bytes(body)
        fields = ["Test", "1.0", "owner/test", "v1.0", self.asset.name,
                  hashlib.sha256(body).hexdigest(), hashlib.sha256(self.clap).hexdigest()]
        self.pins.write_text("\t".join(fields) + "\n")

    def package(self, app):
        self.app.write_bytes(app)
        return subprocess.run(["bash", str(ROOT / "scripts/stick-package.sh"), str(self.app)],
                              env=self.env, capture_output=True, text=True)

    def test_contents_and_reproducibility(self):
        app = app_elf()
        result = self.package(app)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual({p.name for p in self.output.iterdir()}, {NAME, ZIP_NAME, SUM_NAME})
        expected = {
            "LICENSE": "LICENSE",
            "LICENSING.md": "LICENSING.md",
            "THIRD_PARTY.md": "THIRD_PARTY.md",
            "LICENSE-hdslave-plugins.txt": "LICENSE-hdslave-plugins.txt",
            "licenses/CLAP-LICENSE.txt": "third_party/clap/LICENSE",
            "licenses/ZLIB-LICENSE.txt": "third_party/zlib/LICENSE",
            "licenses/DR-LIBS-LICENSE.txt": "third_party/dr_libs/LICENSE",
            "licenses/ABLETON-LINK-LICENSE.txt": "third_party/ableton-link/LICENSE.md",
            "licenses/ABLETON-LINK-GPL-2.0.txt": "third_party/ableton-link/GNU-GPL-v2.0.md",
            "licenses/ASIO-LICENSE.txt": "third_party/ableton-link/modules/asio-standalone/LICENSE_1_0.txt",
            "licenses/FDLIBM-LICENSE.txt": "licenses/FDLIBM-LICENSE.txt",
            "licenses/DEJAVU-LICENSE.txt": "resources/fonts/DEJAVU-LICENSE.txt",
            "licenses/INTER-LICENSE.txt": "resources/fonts/INTER-LICENSE.txt",
            "licenses/JETBRAINSMONO-LICENSE.txt": "resources/fonts/JETBRAINSMONO-LICENSE.txt",
        }
        with zipfile.ZipFile(self.output / ZIP_NAME) as z:
            names = [NAME, f"{DOCS}/INSTALL.txt", f"{DOCS}/PLUGINS.txt", *(f"{DOCS}/{p}" for p in expected)]
            self.assertCountEqual(z.namelist(),
                                  [*names, "Plugins/Test.clap", "Plugins/Test-docs/README.md", self.license_path])
            self.assertEqual(z.read("Plugins/Test.clap"), self.clap)
            self.assertEqual(z.read(self.license_path), self.license_text)
            self.assertIn("https://github.com/owner/test/releases/tag/v1.0", z.read(f"{DOCS}/PLUGINS.txt").decode())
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


    def test_refuses_invalid_plugin_release(self):
        for label, files, has_license, message in [
            ("path traversal", [("Plugins/../bad", b"x")], True, "invalid release path"),
            ("FAT32 path collision", [("Plugins/test.CLAP", b"x")], True, "duplicate package path"),
            ("missing license", [], False, "the hdslave Plug-in License"),
        ]:
            with self.subTest(label=label):
                self.set_release(extra=files, license=has_license)
                result = self.package(app_elf())
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(message, result.stderr)
                self.assertFalse(self.output.exists())
        self.set_release()
        self.asset.write_bytes(self.asset.read_bytes() + b"modified")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("release ZIP does not match its SHA-256 pin", result.stderr)
        self.assertFalse(self.output.exists())


if __name__ == "__main__":
    unittest.main()
