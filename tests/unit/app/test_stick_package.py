#!/usr/bin/env python3
"""Check reproducibility, contents, and input validation of the release ZIPs."""
import hashlib
import importlib.util
import io
import os
import pathlib
import re
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from urllib.error import HTTPError, URLError
import zipfile

ROOT = pathlib.Path(os.environ.get("APP_SOURCE_DIR", pathlib.Path(__file__).resolve().parents[3]))
spec = importlib.util.spec_from_file_location("stick_package", ROOT / "tools/stick-package.py")
packager = importlib.util.module_from_spec(spec)
spec.loader.exec_module(packager)
CMAKE = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
NAME, VERSION = re.search(r"^project\((\S+) VERSION (\S+)", CMAKE, re.M).groups()
DISPLAY = re.search(r'^set\(APP_DISPLAY_NAME "([^"]+)"\)$', CMAKE, re.M)[1]
APP_ID = re.search(r'^set\(APP_INFO_ID "([^"]+)"\)$', CMAKE, re.M)[1]
ZIP_NAME = f"{NAME}-{VERSION}.zip"
DOCS_NAME = f"{NAME}-{VERSION}-docs.zip"
SUM_NAME = f"{NAME}-{VERSION}.sha256"
LV2_NOTICES_NAME = f"{NAME}-{VERSION}-lv2-notices.txt"
PROGRAM = f"app/{NAME}"
LICENSES = "app/LICENSES.txt"
LIST = "package.txt"
BOOT_IMAGE = "autoexec.bin"
LAUNCHER = subprocess.run(["sh", str(packager.boot_folder() / "build.sh"), "id"], capture_output=True, text=True, check=True).stdout.strip()


def app_elf(version=VERSION, app_id=APP_ID, machine=40, flags=0x05000200, elf_type=2, capability=b"FRM1"):
    """Create a minimal ARM ELF with the app-info note the package checks. The four capability bytes after the
    128-byte header are the first-frame flag the launcher looks for."""
    desc = (b"AINF" + struct.pack("<HH", 1, 128 + len(capability)) + DISPLAY.encode().ljust(48, b"\0")
            + version.encode().ljust(24, b"\0") + app_id.encode().ljust(40, b"\0")
            + struct.pack("<HHI", 16, 16, 1) + capability + bytes(16 * 16 * 4))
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
        self.boot_image = bytes(range(256)) * 4
        self.env = {**os.environ, "PACKAGE_DIR": str(self.output), "SOURCE_DATE_EPOCH": "1767225600",
                    "PLUGINS_FROM": str(self.root), "PINS": str(self.pins), "OFFLINE": "1",
                    "LAUNCHER_FROM": str(self.root), "SP16_RELEASE_SUFFIX": ""}
        self.env.pop("GITHUB_REPOSITORY", None)
        self.env.pop("GITHUB_REF", None)
        self.env.pop("GITHUB_SHA", None)
        self.env.pop("DRIFTOS_SOURCE_URL", None)
        self.env.pop("MIDI_CHORD_SETS", None)
        self.set_release()
        self.set_launcher()

    def set_launcher(self, image=None, listed=None, state=LAUNCHER):
        """autoexec.bin and autoexec.txt, as boot/encrypt.py leaves them in boot/."""
        image = self.boot_image if image is None else image
        (self.root / BOOT_IMAGE).write_bytes(image)
        (self.root / "autoexec.txt").write_text(f"{hashlib.sha256(image if listed is None else listed).hexdigest()} {state}\n")

    def set_release(self, extra=(), license=True, clap_path="Plugins/Test.clap", docs_folder="Test-docs",
                    docs_root="Plugins", licenses_sha256=None, manual=True):
        contents = [(clap_path, self.clap)]
        if manual:
            contents.append((f"{docs_root}/Test-docs/README.md", b"Plug-in instructions"))
        if license:
            contents.append((docs_root + self.license_path[len("Plugins"):], self.license_text))
        with io.BytesIO() as stream:
            with zipfile.ZipFile(stream, "w") as archive:
                for name, data in [*contents, *extra]:
                    archive.writestr(name, data)
            body = stream.getvalue()
        self.asset.write_bytes(body)
        fields = ["Test", "1.0", "owner/test", "v1.0", self.asset.name,
                  hashlib.sha256(body).hexdigest(), hashlib.sha256(self.clap).hexdigest()]
        if docs_folder or licenses_sha256 is not None:
            fields.append(docs_folder)
        if licenses_sha256 is not None:
            fields.append(licenses_sha256)
        self.pins.write_text("\t".join(fields) + "\n")

    def package(self, app, *options):
        self.app.write_bytes(app)
        # These offline fixtures have private inputs and outputs. CTest can drop the parent job's
        # lock descriptors, so invoking the worktree-reserving shell wrapper here can deadlock.
        return subprocess.run([sys.executable, str(ROOT / "tools/stick-package.py"), str(self.app), *options],
                              env=self.env, capture_output=True, text=True)

    def test_repository_bundle_matches_documented_releases(self):
        pins = packager.read_pins(ROOT / "tools/bundled-plugins.tsv")
        readme = (ROOT / "README.md").read_text(encoding="utf-8")
        table = readme.split("## Install CLAP plug-ins", 1)[1].split("### Install LV2", 1)[0]
        rows = re.findall(r"^\| ([^|]+) \| \[([^\]]+)\]\(([^)]+)\) \|", table, re.M)
        expected = [(pin["plugin"], pin["version"],
                     f"https://github.com/{pin['repository']}/releases/tag/{pin['tag']}") for pin in pins]
        self.assertCountEqual(rows, expected)
        names = [pin["plugin"] for pin in pins]
        quest = ROOT / "docs/quest"
        manual = (quest / "README.md").read_text(encoding="utf-8")
        web = (quest / "index.html").read_text(encoding="utf-8")
        chapter = manual.split("## Chapter 05:", 1)[1].split("## Chapter 06:", 1)[0]
        section = web.split('id="ch-05"', 1)[1].split("</section>", 1)[0]
        plug = section.split('<table class="plug">', 1)[1].split("</table>", 1)[0]
        self.assertCountEqual(re.findall(r"^\| \*\*([^*]+)\*\* \|", chapter, re.M), names)
        self.assertCountEqual(re.findall(r"<tr><td><b>([^<]+)</b>", plug), names)

    def test_renamed_files_are_known_to_the_scanner_and_bundled_under_one_name(self):
        source = ROOT / "tools/retired-plugins.tsv"
        rows = [line.split("\t") for line in source.read_text(encoding="utf-8").splitlines()
                if not line.startswith("#")]
        old = {row[0].removeprefix("Plugins/").lower() for row in rows if row[0].endswith(".clap")}
        scanner = (ROOT / "src/plugin/scan/Scanner.cpp").read_text(encoding="utf-8")
        ranked = scanner.split("kRetiredFiles {", 1)[1].split("}", 1)[0]
        self.assertEqual(set(re.findall(r'"([^"]+)"', ranked)), old)

        for name, replacement, *_ in rows:
            for files in ({}, {name: (b"", 0)}, {replacement: (b"", 0)}):
                packager.check_retired(source, files)
            with self.assertRaisesRegex(packager.Refused, "is bundled beside its replacement"):
                packager.check_retired(source, {name: (b"", 0), replacement: (b"", 0)})
        broken = self.root / "retired.tsv"
        broken.write_text("Plugins/a.clap\tPlugins/b.clap\t" + "0" * 64 + "\n")
        with self.assertRaisesRegex(packager.Refused, "expected old file, replacement, release, sha256"):
            packager.check_retired(broken, {})

    def test_texts_agree_on_how_to_prepare_and_update_a_stick(self):
        texts = {"INSTALL.txt": " ".join(packager.install_text(packager.identity()).split())}
        for path in ("README.md", "docs/manual/Manual.md", "docs/quest/README.md", "docs/quest/index.html"):
            texts[path] = (ROOT / path).read_text(encoding="utf-8")
        for name, text in texts.items():
            with self.subTest(text=name):
                self.assertEqual(re.findall(r"DriftOS[ -]Setup", text), [])
                # The names of the old layout only where a line is about an old stick
                now = "\n".join(line for line in text.splitlines() if not re.search(r"0\.0\.7|[Oo]lder|[Ee]arlier", line))
                self.assertEqual(re.findall(r"driftos-app|driftos-data|-stick\.zip", now), [])
                for step in (r"FAT32", r"[Ee]verything (<em>|\*)?inside", r"MS-DOS \(FAT\)", r"\bupdates\b", r"[Dd]o not unpack it|unopened",
                             r"(without|\*without\*|<em>without</em>|with) the (USB )?stick"):
                    self.assertTrue(re.search(step, text), step)

    @patch("sys.stderr", new_callable=io.StringIO)
    @patch.dict(os.environ, OFFLINE="0")
    @patch.object(packager.time, "sleep")
    @patch.object(packager, "urlopen")
    def test_interrupted_download_restarts_before_caching(self, open_url, sleep, stderr):
        pin, = packager.read_pins(self.pins)
        data = self.asset.read_bytes()
        cache = self.root / "downloads"
        for error in (TimeoutError("read timed out"), URLError(ConnectionResetError("reset")),
                      HTTPError("test", 503, "unavailable", {}, None)):
            with self.subTest(error=error):
                partial, complete = io.BytesIO(data[:10]), io.BytesIO(data)
                partial.length, complete.length = len(data) - 10, 0
                open_url.side_effect = [error, partial, complete]
                self.assertEqual(packager.fetch_release(pin, None, cache), data)
                self.assertEqual(packager.fetch_release(pin, None, cache), data)
                self.assertEqual(open_url.call_count, 3)
                self.assertEqual(sleep.call_count, 2)
                self.assertIn(self.asset.name, stderr.getvalue())
                cached, = cache.iterdir()
                self.assertEqual(cached.read_bytes(), data)
                cached.unlink()
                open_url.reset_mock()
                sleep.reset_mock()

    @patch("sys.stderr", new_callable=io.StringIO)
    @patch.dict(os.environ, OFFLINE="0")
    @patch.object(packager.time, "sleep")
    @patch.object(packager, "urlopen")
    def test_failed_download_is_bounded_and_never_cached(self, open_url, sleep, stderr):
        pin, = packager.read_pins(self.pins)
        cache = self.root / "downloads"
        wrong = io.BytesIO(b"wrong content")
        wrong.length = 0
        for replies, message in [([TimeoutError("read timed out")] * 3, "test-release.zip: download failed"),
                                 ([HTTPError("test", 404, "missing", {}, None)], "404"),
                                 ([wrong], "SHA-256")]:
            with self.subTest(message=message):
                open_url.side_effect = replies
                with self.assertRaisesRegex(packager.Refused, message):
                    packager.fetch_release(pin, None, cache)
                self.assertEqual(open_url.call_count, len(replies))
                self.assertFalse(cache.exists())
                self.assertEqual(sleep.call_count, len(replies) - 1)
                self.assertEqual(stderr.getvalue().count("retrying"), len(replies) - 1)
                sleep.reset_mock()
                stderr.seek(0)
                stderr.truncate()
                open_url.reset_mock()

    def test_contents_and_reproducibility(self):
        app = app_elf()
        result = self.package(app)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual({p.name for p in self.output.iterdir()}, {NAME, ZIP_NAME, DOCS_NAME, SUM_NAME, LV2_NOTICES_NAME})
        with zipfile.ZipFile(self.output / ZIP_NAME) as z:
            files = {name: z.read(name) for name in z.namelist()}
            self.assertEqual((z.getinfo(PROGRAM).external_attr >> 16) & 0o777, 0o755)
        self.assertCountEqual(files, [LIST, BOOT_IMAGE, PROGRAM, "app/app.ini", LICENSES, "app/MIDI/presets.tsv",
                                      "app/Chords/MIDI.tsv", "app/splash.png", "plugins/Test.clap"])
        self.assertEqual(files[PROGRAM], app)
        self.assertEqual(files[BOOT_IMAGE], self.boot_image)
        self.assertEqual(files["plugins/Test.clap"], self.clap)
        self.assertEqual(files["app/MIDI/presets.tsv"], (ROOT / "resources/midi-guide/presets.tsv").read_bytes())
        self.assertEqual(files["app/Chords/MIDI.tsv"], (ROOT / "resources/chords/Reverie.tsv").read_bytes())
        self.assertNotIn("app/film/driftos-boot.film", files)
        ini = dict(line.split("=") for line in files["app/app.ini"].decode().splitlines() if not line.startswith("#"))
        self.assertEqual(ini, {"name": DISPLAY, "exe": NAME, "data": "data", "conf": f"{NAME}.conf",
                               "prefix": "DRIFTOS_", "animation": "vhs", "splash": "splash.png", "units": "sp16,djs1000"})
        # EMBER16's start menu shows no picture of another size
        self.assertEqual(files["app/splash.png"][:8] + files["app/splash.png"][12:24], b"\x89PNG\r\n\x1a\nIHDR" + struct.pack(">II", 800, 480))

        lines = [line for line in files[LIST].decode().splitlines() if not line.startswith("#")]
        launcher = re.search(r"^#define LAUNCHER_VERSION (\d+)", (ROOT / "boot/src/boot.h").read_text(), re.M)[1]
        self.assertEqual(lines[:5], ["type=app", f"id={NAME}", f"name={DISPLAY}", f"version={VERSION}", f"launcher=driftos {launcher}"])
        self.assertEqual(lines[5:], [*(f"file {hashlib.sha256(files[name]).hexdigest()} {len(files[name])} {name}"
                                       for name in sorted(files) if name != LIST), "end"])

        # One file has the text of every license, each once.
        licenses = files[LICENSES].decode()
        self.assertIn("Find the source code at\nhttps://github.com/hdslave/DriftOS\n", licenses)
        for source in ("LICENSE", "LICENSING.md", "THIRD_PARTY.md", "LICENSE-hdslave-plugins.txt", "third_party/clap/LICENSE",
                       "third_party/lv2/LICENSE", "third_party/serd/LICENSE", "third_party/zlib/LICENSE",
                       "third_party/dr_libs/LICENSE", "third_party/ableton-link/LICENSE.md",
                       "third_party/ableton-link/GNU-GPL-v2.0.md",
                       "third_party/ableton-link/modules/asio-standalone/LICENSE_1_0.txt",
                       "resources/midi-guide/LICENSE.txt", "resources/midi-guide/NOTICE.txt", "licenses/FDLIBM-LICENSE.txt",
                       "licenses/BOOTMENU-LICENSE.txt", "licenses/VMPC2000XL-LICENSE.txt",
                       "resources/fonts/DEJAVU-LICENSE.txt", "resources/fonts/INTER-LICENSE.txt",
                       "resources/fonts/NUNITO-LICENSE.txt",
                       "resources/fonts/JETBRAINSMONO-LICENSE.txt"):
            with self.subTest(license=source):
                self.assertEqual(licenses.count((ROOT / source).read_text(encoding="utf-8").strip("\n")), 1)
        self.assertIn("LICENSE-hdslave-plugins.txt, Test: LICENSE-hdslave-plugin.txt\n", licenses)

        docs = self.documents()
        self.assertEqual({name.split("/")[0] for name in docs},
                         {"INSTALL.txt", "PLUGINS.txt", "LICENSES.txt", f"{DISPLAY} User Manual.pdf", "audio-check", "plug-ins"})
        self.assertEqual(docs["LICENSES.txt"], files[LICENSES])
        self.assertEqual({name for name in docs if name.startswith("plug-ins/")},
                         {"plug-ins/Test/README.md", "plug-ins/Test/licenses/LICENSE-hdslave-plugin.txt"})
        for name in ("A-one-core", "B-core-3-helper", "C-main-64x3", "D-main-128x3", "E-filter-return"):
            self.assertEqual(docs[f"audio-check/core3-ab/{name}.conf"], (ROOT / f"docs/core3-ab/{name}.conf").read_bytes())
        self.assertEqual(docs["audio-check/core3-ab.md"], (ROOT / "docs/core3-ab.md").read_bytes())
        self.assertEqual(docs["audio-check/bench_sp16_codec.py"], (ROOT / "tests/bench/bench_sp16_codec.py").read_bytes())
        self.assertIn("https://github.com/owner/test/releases/tag/v1.0", docs["PLUGINS.txt"].decode())
        self.assertIn(f"{DISPLAY} {VERSION}", docs["INSTALL.txt"].decode())
        self.assertIn(ZIP_NAME, docs["INSTALL.txt"].decode())

        self.assertEqual((self.output / NAME).read_bytes(), app)
        notices = (self.output / LV2_NOTICES_NAME).read_bytes()
        for library in ("lv2", "serd"):
            self.assertIn((ROOT / "third_party" / library / "LICENSE").read_bytes().rstrip(b"\n"), notices)
        sums = (self.output / SUM_NAME).read_text().splitlines()
        self.assertEqual(sums, [
            f"{hashlib.sha256((self.output / item).read_bytes()).hexdigest()}  {item}"
            for item in (NAME, ZIP_NAME, DOCS_NAME, LV2_NOTICES_NAME)
        ])
        first = [(self.output / name).read_bytes() for name in (ZIP_NAME, DOCS_NAME)]
        self.assertEqual(self.package(app).returncode, 0)
        self.assertEqual([(self.output / name).read_bytes() for name in (ZIP_NAME, DOCS_NAME)], first)

    def documents(self):
        with zipfile.ZipFile(self.output / DOCS_NAME) as archive:
            return {name: archive.read(name) for name in archive.namelist()}

    # What was the content of a document that a release up to 0.0.7 put on the stick: boot/src/install/manuals.h has its sum.
    MANUAL = b"audio_filter_return_headroom=0\n"

    # Files as they are on the sticks of earlier releases and of the apps DriftOS can take over from, beside a user's own.
    USER_FILES = {
        "Projects/Song/Song.sixteen": b"project", "Projects/Song/Samples/kick.wav": b"project sample",
        "Samples/loop.wav": b"sample", "Samples/Recordings/take 1.wav": b"recording",
        "Presets/Plugins/Anvil/Mine.preset": b"preset", "Presets/FX/Echo.fx": b"fx preset",
        "Plugins/Mine.clap": b"added plug-in", "Plugins/mine.lv2/manifest.ttl": b"added LV2",
        "PluginDocs/Mine-docs/README.md": b"its documentation", "MIDI/Guides/synth.tsv": b"MIDI guide",
        "PIONEER DJ SAMPLER/Samples/stock.wav": b"stock sample", "Music/track.wav": b"other file",
        "notes.txt": b"loose file", f"{NAME}.conf": b"headroom=1", "bootmenu.conf": b"menu", "apps/other": b"app",
    }
    STICKS = {
        "empty": {},
        "0.0.7": {
            BOOT_IMAGE: b"old menu", NAME: b"old app", "Plugins/Test.clap": b"old plug-in",
            "Plugins/minitonic.clap": b"old name", "PluginDocs/Test-docs/README.md": MANUAL,
            f"{NAME}-data/{NAME}-docs/INSTALL.txt": MANUAL,
            f"{NAME}-data/{NAME}/MIDI/presets.tsv": b"edited presets", f"{NAME}-data/{NAME}/Chords/MIDI.tsv": b"chords",
            f"{NAME}-data/{NAME}/Chords/User.tsv": b"own chords", f"{NAME}-data/{NAME}/System/settings.txt": b"settings",
            f"{NAME}-data/{NAME}/Projects/Old.sixteen": b"older library", **USER_FILES},
        "hdslaveOS-SP16": {
            BOOT_IMAGE: b"old menu", "hdslaveos-sp16": b"old app", "hdslaveos-sp16.conf": b"conf",
            "hdslaveos-sp16-data/hdslaveos-sp16/Projects/P.sixteen": b"project",
            "hdslaveos-sp16-data/hdslaveos-sp16/System/settings.txt": b"settings", **USER_FILES},
        "freesp16": {BOOT_IMAGE: b"menu", "freesp16": b"app", "freesp16-data/project.json": b"project", **USER_FILES},
        "this layout": {
            BOOT_IMAGE: b"old launcher", f"apps/{NAME}/{NAME}": b"old app", f"apps/{NAME}/package.txt": b"end\n",
            f"data/{NAME}/System/settings.txt": b"settings", "data/presets/FX/Echo.fx": b"preset",
            "data/sp16app/sp16app_settings.xml": b"settings", **USER_FILES},
        # EMBER16 1.1.3's stick ZIP, the settings it writes and the stock program's folders (STICK.md of sp16plugins).
        "DriftOS, EMBER16 and the stock program": {
            BOOT_IMAGE: b"Ember16 boot", f"apps/{NAME}/{NAME}": b"old app",
            "apps/sp16app/sp16app": b"EMBER16", "apps/sp16app/app.ini": b"name=EMBER16", "README-STICK.txt": b"notes",
            "sp16app-data/sp16app_settings.xml": b"settings", "sp16app-system/Plugins/Theirs.clap": b"plug-in",
            "PIONEER DJ SAMPLER/Projects/Song.prj": b"project", "PIONEER DJ SAMPLER/Projects/Song.tpkg": b"package",
            "PIONEER DJ SAMPLER/Samples/Saved/Song/take.wav": b"sample", "PIONEER DJ SAMPLER/Scenes/A.scn": b"scene",
            "PIONEER DJ SAMPLER/RenderedAudio/mix.wav": b"render", "PIONEER DJ SAMPLER/System/data.rsm": b"resume",
            **USER_FILES},
    }

    @staticmethod
    def tree(root):
        return {path.relative_to(root).as_posix(): path.read_bytes() for path in root.rglob("*") if path.is_file()}

    def write_stick(self, name):
        stick = self.root / "stick"
        shutil.rmtree(stick, ignore_errors=True)
        for path, data in self.STICKS[name].items():
            (stick / path).parent.mkdir(parents=True, exist_ok=True)
            (stick / path).write_bytes(data)
        return stick

    # Where files of the user's are after the first start with this layout; everything else stays where it is.
    MOVED = [("driftos-data/driftos/Projects/Old.sixteen", None), ("driftos-data/", "data/"), ("hdslaveos-sp16-data/", "data/")]

    def test_the_launcher_installs_the_package(self):
        """The whole way on this PC: the ZIP in updates on every kind of stick, and its files on a new stick, with the
        launcher of boot/. Every file of the user's stays, byte for byte."""
        launcher = self.root / "launcher"
        subprocess.run(["sh", str(ROOT / "boot/build.sh"), "host", str(launcher)], check=True)
        self.assertEqual(self.package(app_elf()).returncode, 0)
        with zipfile.ZipFile(self.output / ZIP_NAME) as archive:
            files = {name: archive.read(name) for name in archive.namelist()}
        installed = {f"apps/{NAME}/{path[4:]}": data for path, data in files.items() if path.startswith("app/")}
        installed |= {f"apps/{NAME}/{LIST}": files[LIST], "Plugins/Test.clap": self.clap}

        replaced = {BOOT_IMAGE, NAME, f"apps/{NAME}/{NAME}", f"apps/{NAME}/{LIST}"}
        manuals = {f"{NAME}-data/{NAME}-docs/INSTALL.txt", "PluginDocs/Test-docs/README.md"}
        for name, before in self.STICKS.items():
            for unpacked in (False, True):
                with self.subTest(stick=name, unpacked=unpacked):
                    if unpacked and name != "empty":
                        continue
                    stick = self.write_stick(name)
                    stick.mkdir(exist_ok=True)
                    if unpacked:
                        with zipfile.ZipFile(self.output / ZIP_NAME) as archive:
                            archive.extractall(stick)
                    else:
                        (stick / "updates").mkdir()
                        shutil.copy(self.output / ZIP_NAME, stick / "updates")
                    run = subprocess.run([str(launcher), "install", "--stick", str(stick)], capture_output=True, text=True)
                    self.assertEqual(run.returncode, 0, run.stdout)
                    after = self.tree(stick)
                    own = {path: data for path, data in after.items() if not path.startswith("data/bootmenu/")}
                    test_clap = before.get("Plugins/Test.clap")  # one that no release brought is the user's
                    expected = {**installed, **({"Plugins/Test.clap": test_clap} if test_clap else {})}
                    if unpacked or name != "empty":
                        expected[BOOT_IMAGE] = self.boot_image
                    self.assertEqual({path: own.get(path) for path in expected}, expected)
                    for path, data in before.items():
                        if path in replaced or path in manuals:
                            continue
                        places = [path, *(new + path[len(old):] for old, new in self.MOVED if new and path.startswith(old))]
                        self.assertIn(data, [after.get(place) for place in places], path)
                    self.assertFalse(manuals & set(after) if name != "this layout" else set())
                    self.assertEqual([p for p in after if p.startswith(("updates/", "app/", "plugins/"))], [])
                    found = subprocess.run([str(launcher), "list", "--stick", str(stick)], check=True, capture_output=True, text=True).stdout
                    self.assertIn(f"{NAME}@stick\t{DISPLAY}\t{VERSION}\t", found)

    @staticmethod
    def tree(root):
        return {path.relative_to(root).as_posix(): path.read_bytes() for path in root.rglob("*") if path.is_file()}

    def test_refuses_a_zip_with_a_file_in_the_wrong_place(self):
        self.assertEqual(self.package(app_elf()).returncode, 0)
        with zipfile.ZipFile(self.output / ZIP_NAME) as archive:
            good = {name: archive.read(name) for name in archive.namelist()}
        packager.check_layout(good, NAME)
        for path, message in [
                *((path, "does not belong") for path in ("Projects/a", "README.txt", NAME, "apps/x", "data/x", "updates/x",
                  "PIONEER DJ SAMPLER/x", "app/loose", "app/docs/a", "plugins/a.txt", "plugins/More/B.clap", "kernel/x", "app/")[:-1]),
                ("app/", "invalid path"), ("app/.hidden", "invalid path"), (f"app/{'x' * 200}", "invalid path"), ("app/../x", "invalid path"),
                ("/x", "invalid path"), ("app\\x", "invalid path"), (PROGRAM.upper(), "appears twice"), ("plugins/More.clap", "does not list its files")]:
            with self.subTest(path=path), self.assertRaisesRegex(packager.Refused, message):
                packager.check_layout({**good, path: b"x"}, NAME)
        for missing in good:
            message = "does not list its files" if missing == "plugins/Test.clap" else "is missing"
            with self.subTest(missing=missing), self.assertRaisesRegex(packager.Refused, message):
                packager.check_layout({path: data for path, data in good.items() if path != missing}, NAME)
        with self.assertRaisesRegex(packager.Refused, "does not list its files"):
            packager.check_layout({**good, PROGRAM: b"changed"}, NAME)

    def test_check_zip_checks_a_finished_package(self):
        self.assertEqual(self.package(app_elf()).returncode, 0)
        command = [sys.executable, str(ROOT / "tools/stick-package.py"), "--check-zip"]
        good = self.output / ZIP_NAME
        self.assertEqual(subprocess.run([*command, str(good)], capture_output=True).returncode, 0)

        with zipfile.ZipFile(good) as archive:
            files = {name: archive.read(name) for name in archive.namelist()}
        whole = files[LIST].decode()
        entry = next(line for line in whole.splitlines() if line.startswith("file "))
        lists = [("empty", "", "does not list"), ("cut off", whole.removesuffix("end\n"), "does not list"),
                 ("no text", b"\xff\xfe", "does not list"), ("a file twice", whole.replace(entry, f"{entry}\n{entry}"), "does not list")]
        lists += [(f"file {rest}", whole.replace(entry, f"file {rest}"), "does not list")
                  for rest in ("", "x", "0 1", "0 many app/x")]
        for key in ("type", "id", "name", "version", "launcher"):
            line = next(line for line in whole.splitlines() if line.startswith(f"{key}="))
            lists += [(f"{line[:5]}: {name}", whole.replace(line + "\n", other), f"has no usable {key}")
                      for name, other in (("missing", ""), ("empty", f"{key}=\n"))]
        broken = self.root / "broken.zip"
        for name, text, message in lists:
            with self.subTest(list=name):
                with zipfile.ZipFile(broken, "w") as archive:
                    for path, body in {**files, LIST: text}.items():
                        archive.writestr(path, body)
                run = subprocess.run([*command, str(broken)], capture_output=True, text=True)
                self.assertEqual(run.returncode, 1, run.stderr)
                self.assertRegex(run.stderr, rf"\Astick-package: release ZIP: {LIST} {message}")

        with zipfile.ZipFile(good, "a") as archive:
            archive.writestr("Plugins/Test.clap", b"x")
        run = subprocess.run([*command, str(good)], capture_output=True, text=True)
        self.assertEqual(run.returncode, 1)
        self.assertIn("a file appears twice", run.stderr)

    def test_program_reads_the_folder_the_package_installs(self):
        installed = (ROOT / "src/app/PackagedFile.cpp").read_text(encoding="utf-8")
        self.assertIn(f'stick / "apps" / "{NAME}"', installed)
        self.assertIn(f'folder / "{packager.PACKAGE_LIST}"', installed)
        # The copies that ZIPs up to 0.0.7 left in the library. Nothing is added here: later ZIPs leave none.
        self.assertEqual(len(re.findall(r'"sha256:[0-9a-f]{64}"', installed)), 2)

    def test_includes_every_supplied_chord_set_in_a_separate_bank(self):
        bank = self.root / "MIDI.tsv"
        pads = "\tC|0|48,52,55" * 8
        data = "DriftOS Chords 1\n" + "".join(f"Set {i}\tExample{pads}\n" for i in range(1, 295))
        bank.write_text(data, encoding="utf-8")
        self.env["MIDI_CHORD_SETS"] = str(bank)
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.output / ZIP_NAME) as z:
            self.assertEqual(z.read("app/Chords/MIDI.tsv").decode("utf-8"), data)
        bank.write_bytes(b"DriftOS Chords 1\n\xff")
        result = self.package(app_elf())
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("MIDI_CHORD_SETS must be a UTF-8", result.stderr)

    def test_ci_package_links_to_its_source_commit(self):
        revision = "0123456789abcdef" * 2 + "01234567"
        self.env.update(GITHUB_REPOSITORY="owner/DriftOS", GITHUB_REF="refs/heads/main", GITHUB_SHA=revision)
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.output / ZIP_NAME) as archive:
            licenses = archive.read(LICENSES).decode()
            self.assertIn(f"Find the source code at\nhttps://github.com/owner/DriftOS/tree/{revision}\n", licenses)
            self.assertNotIn("/releases/download/", licenses)

    def test_custom_and_archived_source_links(self):
        ident = packager.identity()
        archive_url = "https://example.org/source/release.tar.gz"
        custom = "https://example.org/source/custom.tar.gz?build=7&format=gzip"
        (self.root / "SOURCE-URL.txt").write_text(archive_url + "\n")
        with patch.object(packager, "ROOT", self.root), patch.dict(os.environ, self.env, clear=True):
            self.assertEqual(packager.source_url(ident), archive_url)
            revision = "e" * 40
            with patch.dict(os.environ, GITHUB_REPOSITORY="owner/DriftOS", GITHUB_SHA=revision):
                self.assertEqual(packager.source_url(ident), f"https://github.com/owner/DriftOS/tree/{revision}")
                with patch.dict(os.environ, DRIFTOS_SOURCE_URL=custom):
                    self.assertEqual(packager.source_url(ident), custom)
            for invalid in ("https://example.org/source/broken path", "https://example.org:bad/source"):
                with self.subTest(url=invalid), patch.dict(os.environ, DRIFTOS_SOURCE_URL=invalid):
                    with self.assertRaisesRegex(packager.Refused, "HTTP or HTTPS source URL"):
                        packager.source_url(ident)

    def test_experimental_package_matches_its_executable_and_release_tag(self):
        self.check_prerelease_package("-experimental")

    def test_fix1_package_matches_its_executable_and_release_tag(self):
        self.check_prerelease_package("-fix1")

    def test_fix2_package_matches_its_executable_and_release_tag(self):
        self.check_prerelease_package("-fix2")

    def test_alpha_package_matches_its_executable_and_release_tag(self):
        self.check_prerelease_package("-alpha")

    def check_prerelease_package(self, suffix):
        self.env["SP16_RELEASE_SUFFIX"] = suffix
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("app-info says", result.stderr)
        self.assertFalse(self.output.exists())

        version = VERSION + suffix
        self.env["GITHUB_REF"] = f"refs/tags/v{version}"
        app = app_elf(version=version)
        result = self.package(app)
        self.assertEqual(result.returncode, 0, result.stderr)
        stem = f"{NAME}-{version}"
        self.assertEqual({p.name for p in self.output.iterdir()},
                         {NAME, f"{stem}.zip", f"{stem}-docs.zip", f"{stem}.sha256", f"{stem}-lv2-notices.txt"})
        with zipfile.ZipFile(self.output / f"{stem}.zip") as archive:
            self.assertEqual(archive.read(PROGRAM), app)
            licenses = archive.read(LICENSES).decode()
            self.assertIn(f"\nversion={version}\n", archive.read(LIST).decode())
            self.assertIn(f"/releases/download/v{version}/{stem}-source.tar.gz", licenses)
        with zipfile.ZipFile(self.output / f"{stem}-docs.zip") as docs:
            self.assertIn(f"/releases/download/v{version}/{stem}-source.tar.gz", docs.read("INSTALL.txt").decode())

    def test_rejects_wrong_executable(self):
        for label, app, message in [
            ("malformed", b"not ELF", "not an ELF file"),
            ("desktop", app_elf(machine=62), "not 32-bit little-endian ARM"),
            ("hard-float", app_elf(flags=0x05000400), "soft-float"),
            ("wrong version", app_elf(version="0.0.0"), "app-info says"),
            ("wrong identity", app_elf(app_id="org.freesp16.app"), "app-info says"),
            ("no first-frame flag", app_elf(capability=b""), "no first-frame receipt"),
            ("another capability", app_elf(capability=b"NONE"), "no first-frame receipt"),
        ]:
            with self.subTest(label=label):
                result = self.package(app)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(message, result.stderr)
                self.assertFalse(self.output.exists())


    def check_launcher(self):
        return subprocess.run([sys.executable, str(ROOT / "tools/stick-package.py"), "--check-launcher"], env=self.env, capture_output=True, text=True)

    def test_refuses_a_launcher_that_is_not_the_one_in_boot(self):
        other = bytes(512)
        for label, change, message in [
            ("another image", dict(listed=other), "is not the file that boot/autoexec.txt describes"),
            ("partial sector", dict(image=self.boot_image[:-1]), "is not the file that boot/autoexec.txt describes"),
            ("empty", dict(image=b""), "is not the file that boot/autoexec.txt describes"),
            ("older source", dict(state="0123456789ab"), f"was made from 0123456789ab, and boot/ is now {LAUNCHER}"),
        ]:
            with self.subTest(label=label):
                self.set_launcher(**change)
                result = self.package(app_elf())
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(message, result.stderr)
                self.assertFalse(self.output.exists())
                self.assertEqual(self.check_launcher().returncode, 1)
        self.set_launcher()
        self.assertEqual(self.check_launcher().returncode, 0)
        (self.root / BOOT_IMAGE).unlink()
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("the launcher boot/autoexec.bin is missing. Make it with boot/encrypt.py", result.stderr)
        self.assertFalse(self.output.exists())

        # A build for the tests can do without. Its name keeps it from being taken for a release.
        result = self.package(app_elf(), "--without-launcher")
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.output / f"{NAME}-{VERSION}-without-launcher.zip") as archive:
            self.assertEqual({path.split("/")[0] for path in archive.namelist()}, {LIST, "app", "plugins"})
        self.assertFalse((self.output / ZIP_NAME).exists())

    def test_brings_a_single_file_for_each_plugin(self):
        for clap, docs in (("Plugins/Test.clap", "Plugins"), ("Plugins/Test/Test.clap", "PluginDocs")):
            with self.subTest(clap=clap):
                self.set_release(clap_path=clap, docs_root=docs)
                result = self.package(app_elf())
                self.assertEqual(result.returncode, 0, result.stderr)
                with zipfile.ZipFile(self.output / ZIP_NAME) as archive:
                    self.assertEqual([path for path in archive.namelist() if path.startswith("plugins")], ["plugins/Test.clap"])
                self.assertIn(f"Plugins/Test.clap  SHA-256 {hashlib.sha256(self.clap).hexdigest()}",
                              self.documents()["PLUGINS.txt"].decode().splitlines())
                shutil.rmtree(self.output)
        self.set_release(extra=[("Plugins/Test/factory.preset", b"factory data")], docs_root="PluginDocs")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("Plugins/Test/factory.preset: a bundled plug-in must be one .clap file", result.stderr)

    def test_list_names_every_file_an_earlier_zip_brought(self):
        clap = hashlib.sha256(b"new").hexdigest()
        pin = {"plugin": "Slink", "version": "2", "clap_sha256": clap}
        plugins = packager.single_files({"Plugins/New.clap": (b"new", 0o755)}, [pin])
        self.assertEqual(plugins, {"plugins/New.clap": (b"new", 0o755)})
        retired = [["Plugins/Old.clap", "Plugins/New.clap", "1", "1" * 64], ["PluginDocs/a", "PluginDocs/b", "1", "1" * 64],
                   ["Plugins/Other.clap", "Plugins/Another.clap", "1", "1" * 64]]
        shipped = [["Slink", "1", "2" * 64], ["Mist", "1", "3" * 64], ["Slink", "2", clap]]
        earlier = packager.earlier_plugins([pin], plugins, retired, shipped)
        self.assertEqual(earlier, {"plugins/New.clap": [("2" * 64, "plugins/New.clap"), ("1" * 64, "plugins/Old.clap")]})
        text = packager.package_list(packager.identity(), plugins, earlier).splitlines()
        self.assertEqual(text[-4:], [f"file {clap} 3 plugins/New.clap", f"old {'2' * 64} plugins/New.clap",
                                     f"old {'1' * 64} plugins/Old.clap", "end"])
        with self.assertRaisesRegex(packager.Refused, "Slink 2: add its line to tools/shipped-plugins.tsv"):
            packager.earlier_plugins([pin], plugins, retired, shipped[:2])

    def test_every_pinned_plugin_is_in_the_shipped_list(self):
        shipped = packager.read_table(ROOT / "tools/shipped-plugins.tsv", packager.SHIPPED_COLUMNS)
        self.assertEqual(len({sha for _, _, sha in shipped}), len(shipped))
        for pin in packager.read_pins(ROOT / "tools/bundled-plugins.tsv"):
            self.assertIn([pin["plugin"], pin["version"], pin["clap_sha256"]], shipped)

    def test_moves_documentation_out_of_the_search_root(self):
        self.set_release(extra=[("PluginDocs/Test-docs/", b""), ("Plugins/Test-docs/INSTALL.txt", b"Unzip at the root")],
                         docs_folder="Test-docs")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.output / ZIP_NAME) as archive:
            self.assertEqual([path for path in archive.namelist() if path.endswith((".clap", ".md"))], ["plugins/Test.clap"])
            self.assertEqual(archive.read("plugins/Test.clap"), self.clap)
        docs = self.documents()
        self.assertEqual(docs["plug-ins/Test/README.md"], b"Plug-in instructions")
        self.assertFalse(any("Test-docs" in path for path in docs))
        # Its steps are for a plug-in that is not on the stick yet, and end in another folder.
        self.assertNotIn("plug-ins/Test/INSTALL.txt", docs)
        license_path = f"plug-ins/Test/{self.license_path.split('/', 2)[2]}"
        self.assertEqual(docs[license_path], self.license_text)
        self.assertIn(license_path, docs["PLUGINS.txt"].decode().splitlines())

    def test_only_moves_separate_documentation(self):
        data = "Plugins/Test-docs/factory.preset"
        self.set_release(extra=[(data, b"factory data")], docs_folder="")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("must be one .clap file", result.stderr)

        self.set_release(extra=[(data, b"factory data")], docs_folder="Test-docs")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("unexpected file in the declared docs folder", result.stderr)

        self.set_release(clap_path="Plugins/Test-docs/Test.clap", docs_folder="Test-docs")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("expected a separate Plugins/Test-docs/", result.stderr)

    def test_accepts_shared_documentation(self):
        self.set_release(extra=[("PluginDocs/", b"")], docs_folder="Test-docs", docs_root="PluginDocs")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 0, result.stderr)
        docs = self.documents()
        self.assertEqual(docs["plug-ins/Test/README.md"], b"Plug-in instructions")
        shared_license = "plug-ins/Test" + self.license_path[len("Plugins/Test-docs"):]
        self.assertEqual(docs[shared_license], self.license_text)
        self.assertIn(shared_license, docs["PLUGINS.txt"].decode().splitlines())

    def test_individual_mit_notices_reach_the_stick_and_the_manuals(self):
        notices = {"MIT-CLAP.txt": b"CLAP notice", "MIT-0-dr-flac.txt": b"Decoder notice"}
        self.set_release(extra=[("PluginDocs/Test-docs/" + name, body) for name, body in notices.items()],
                         docs_folder="Test-docs", docs_root="PluginDocs")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 0, result.stderr)
        docs = self.documents()
        with zipfile.ZipFile(self.output / ZIP_NAME) as archive:
            licenses = archive.read(LICENSES)
        for name, body in notices.items():
            self.assertIn(body, licenses)
            self.assertEqual(docs["plug-ins/Test/" + name], body)

    def test_pinned_release_notices(self):
        path = "PluginDocs/Test-docs/LICENSES.txt"
        notices = b"MIT and font notices"
        digest = hashlib.sha256(notices).hexdigest()
        self.set_release(extra=[(path, notices)], license=False, docs_folder="Test-docs",
                         docs_root="PluginDocs", licenses_sha256=digest)
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.output / ZIP_NAME) as archive:
            self.assertIn("  Test: LICENSES.txt\n", archive.read(LICENSES).decode())
            self.assertIn(notices.decode(), archive.read(LICENSES).decode())
        docs = self.documents()
        self.assertEqual(docs["plug-ins/Test/LICENSES.txt"], notices)
        self.assertIn("plug-ins/Test/LICENSES.txt", docs["PLUGINS.txt"].decode().splitlines())

    def test_release_notices_require_matching_pin_and_path(self):
        path = "PluginDocs/Test-docs/LICENSES.txt"
        notices = b"MIT and font notices"
        digest = hashlib.sha256(notices).hexdigest()
        for label, extra, folder, pin, hdslave, message in [
            ("unlisted", [(path, notices)], "Test-docs", None, False, "hdslave Plug-in License"),
            ("absent", [], "Test-docs", digest, True, path),
            ("changed", [(path, b"changed")], "Test-docs", digest, True, "does not match its SHA-256 pin"),
            ("wrong folder", [(path, notices)], "Other-docs", digest, False, "Other-docs/LICENSES.txt"),
            ("missing folder", [(path, notices)], "", digest, False, "requires a docs folder"),
            ("bad hash", [(path, notices)], "Test-docs", digest[:-1], False, "requires a docs folder"),
        ]:
            with self.subTest(label=label):
                self.set_release(extra=extra, license=hdslave, docs_folder=folder,
                                 docs_root="PluginDocs", licenses_sha256=pin)
                result = self.package(app_elf())
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(message, result.stderr)
                self.assertFalse(self.output.exists())

    def set_dragged_release(self, extra=(), folder="Test", clap="Test.clap"):
        """A plug-in ZIP with what the user drags into Plugins/ (sp16plugins SPEC 2.5)."""
        notices = b"MIT and font notices"
        self.set_release(extra=[(f"{folder}/docs/README.md", b"Plug-in instructions"),
                                (f"{folder}/docs/LICENSES.txt", notices), *extra],
                         license=False, clap_path=clap, docs_root=f"{folder}/docs", docs_folder="Test-docs",
                         licenses_sha256=hashlib.sha256(notices).hexdigest())

    def test_accepts_a_release_to_drag_into_plugins(self):
        self.set_dragged_release(extra=[("Test/", b""), ("Test/docs/", b"")])
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.output / ZIP_NAME) as archive:
            self.assertEqual(archive.read("plugins/Test.clap"), self.clap)
        docs = self.documents()
        self.assertEqual(docs["plug-ins/Test/README.md"], b"Plug-in instructions")
        self.assertFalse(any("/Test/docs/" in name for name in docs))
        self.assertIn("plug-ins/Test/LICENSES.txt", docs["PLUGINS.txt"].decode().splitlines())

    def test_accepts_a_release_with_its_licenses_beside_the_plugin(self):
        notices = b"MIT and font notices"
        for label, text, pin in (("pinned notices", notices, hashlib.sha256(notices).hexdigest()),
                                 ("the hdslave license among others", b"One\n\n" + self.license_text + b"\nTwo\n", None)):
            with self.subTest(label=label):
                shutil.rmtree(self.output, ignore_errors=True)
                self.set_release(license=False, clap_path="Test.clap", docs_root="Test/docs", docs_folder="Test-docs" if pin else "",
                                 licenses_sha256=pin, manual=False,
                                 extra=[("package.txt", b"type=plugin\nname=Test\nend\n"), ("LICENSES.txt", text)])
                result = self.package(app_elf())
                self.assertEqual(result.returncode, 0, result.stderr)
                with zipfile.ZipFile(self.output / ZIP_NAME) as archive:
                    self.assertEqual([name for name in archive.namelist() if name.startswith("plugins/")], ["plugins/Test.clap"])
                    self.assertIn(text.decode(), archive.read(LICENSES).decode())
                    self.assertNotIn(b"type=plugin", archive.read(LIST))
                docs = self.documents()
                self.assertEqual([name for name in docs if name.startswith("plug-ins/")], ["plug-ins/Test/LICENSES.txt"])

    def test_refuses_licenses_beside_the_plugin_that_are_not_the_right_ones(self):
        for label, text, pin, message in (("changed", b"changed", hashlib.sha256(b"notices").hexdigest(), "does not match its SHA-256 pin"),
                                          ("without the hdslave license", b"notices", None, "hdslave Plug-in License")):
            with self.subTest(label=label):
                self.set_release(license=False, clap_path="Test.clap", docs_root="Test/docs", docs_folder="Test-docs" if pin else "",
                                 licenses_sha256=pin, manual=False, extra=[("LICENSES.txt", text)])
                result = self.package(app_elf())
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(message, result.stderr)
                self.assertFalse(self.output.exists())

    def test_refuses_an_invalid_release_to_drag_into_plugins(self):
        for label, kwargs, message in [
            ("two folders", {"extra": [("Other/x", b"x")]}, "must be under one folder"),
            ("file beside it", {"extra": [("README.txt", b"x")]}, "must be under one Plugins/"),
            ("mixed with the old form", {"extra": [("Plugins/x/y", b"x")]}, "invalid release path"),
            ("traversal", {"extra": [("Test/../x", b"x")]}, "invalid release path"),
            ("second binary", {"extra": [("Second.clap", self.clap)]}, "expected one .clap"),
            ("binary in the folder", {"clap": "Test/Test.clap"}, "expected one .clap"),
            ("binary in the docs", {"extra": [("Test/docs/Second.clap", self.clap)]}, "one PluginDocs/<Name>-docs/"),
        ]:
            with self.subTest(label=label):
                self.set_dragged_release(**kwargs)
                result = self.package(app_elf())
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(message, result.stderr)
                self.assertFalse(self.output.exists())

    def test_refuses_invalid_plugin_release(self):
        symlink = zipfile.ZipInfo("Plugins/Test-docs/link")
        symlink.create_system = 3
        symlink.external_attr = (stat.S_IFLNK | 0o777) << 16
        for label, files, has_license, message in [
            ("path traversal", [("Plugins/../bad", b"x")], True, "invalid release path"),
            ("folder traversal", [("Plugins/../bad/", b"")], True, "invalid release path"),
            ("reserved runtime filename", [("Plugins/Test-docs/wave:rev.bin", b"x")], True, "invalid release path"),
            ("control character", [("Plugins/Test-docs/wave\n2.bin", b"x")], True, "invalid release path"),
            ("trailing space in docs folder", [("PluginDocs/Test-docs/notes /README", b"x")],
             True, "invalid release path"),
            ("trailing period in a directory entry", [("Plugins/Test-docs/data./", b"")], True, "invalid release path"),
            ("presets folder", [("Presets/", b"")], True, "invalid release path"),
            ("symbolic link", [(symlink, b"README.md")], True, "invalid release path"),
            ("FAT32 path collision", [("Plugins/test.CLAP", b"x")], True, "duplicate package path"),
            ("FAT32 folder collision", [("Plugins/test-DOCS/info", b"x")], True, "duplicate package path"),
            ("file as folder", [("Plugins/Test-docs/README.md/child", b"x")], True, "duplicate package path"),
            ("loose data", [("Plugins/readme.txt", b"x")], True, "must be under one Plugins/"),
            ("second data folder", [("Plugins/other/data", b"x")], True, "must be under one Plugins/"),
            ("loose documentation", [("PluginDocs/README.md", b"x")], True, "one PluginDocs/<Name>-docs/"),
            ("extra docs folder", [("PluginDocs/Other-docs/", b""), ("PluginDocs/Test-docs/README", b"x")],
             True, "one PluginDocs/<Name>-docs/"),
            ("binary in shared docs", [("PluginDocs/Test-docs/Second.CLAP", self.clap)],
             True, "one PluginDocs/<Name>-docs/"),
            ("missing license", [], False, "the hdslave Plug-in License"),
        ]:
            with self.subTest(label=label):
                self.set_release(extra=files, license=has_license)
                result = self.package(app_elf())
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(message, result.stderr)
                self.assertFalse(self.output.exists())
        self.set_release(clap_path="Plugins/a/b/Test.clap")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("expected one .clap", result.stderr)
        self.set_release()
        self.asset.write_bytes(self.asset.read_bytes() + b"modified")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("release ZIP does not match its SHA-256 pin", result.stderr)
        self.assertFalse(self.output.exists())

    def test_accepts_root_license_txt_matching_hdslave_license(self):
        root_license = "PluginDocs/Test-docs/LICENSE.txt"
        named_license = "PluginDocs/Test-docs/licenses/LICENSE-hdslave-plugin.txt"
        self.set_release(extra=[(root_license, b"other license")], license=False,
                         docs_folder="Test-docs", docs_root="PluginDocs")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("hdslave Plug-in License", result.stderr)
        self.assertFalse(self.output.exists())

        self.set_release(extra=[(root_license, self.license_text)], license=False,
                         docs_folder="Test-docs", docs_root="PluginDocs")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 0, result.stderr)
        docs = self.documents()
        self.assertEqual(docs["plug-ins/Test/LICENSE.txt"], self.license_text)
        self.assertIn("plug-ins/Test/LICENSE.txt", docs["PLUGINS.txt"].decode().splitlines())

        self.set_release(extra=[(root_license, self.license_text), (named_license, self.license_text)],
                         license=False, docs_folder="Test-docs", docs_root="PluginDocs")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 0, result.stderr)
        plugins_txt = self.documents()["PLUGINS.txt"].decode().splitlines()
        self.assertIn("plug-ins/Test/licenses/LICENSE-hdslave-plugin.txt", plugins_txt)
        self.assertNotIn("plug-ins/Test/LICENSE.txt", plugins_txt)


if __name__ == "__main__":
    unittest.main()
