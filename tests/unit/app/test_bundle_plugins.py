#!/usr/bin/env python3
"""tools/bundle-plugins.py lays out pinned plug-in release ZIPs as the USB stick and refuses anything else: a ZIP or a
.clap whose SHA-256 differs from its pin, an object that is not a 32-bit soft-float EABI5 ARM one, an app without an
app-info note or whose note names an unexpected app ID or version, a path outside the stick, a file
at the stick root, in apps/, in Presets/ or in the app's own data outside Plugins/, a link, two plug-ins in one ZIP and
two plug-ins writing one file. Plug-ins land in the shared Plugins/ folder, whether the ZIP uses that layout or the
earlier <app>-data/<app>/Plugins/ one. A refused run writes nothing. A good run is reproducible. No network: every run
is --offline with --from. scripts/stick-package.sh, the packaging step, writes the program, the stick ZIP named after
the version and their SHA-256s, and nothing when the bundler refuses. The app is a stand-in ARM ELF carrying an app-info
note, not the unit build. Ported from v1 tests/unit/app/test_bundle_plugins.py."""
import hashlib
import io
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile

root = pathlib.Path(os.environ.get("APP_SOURCE_DIR", pathlib.Path(__file__).resolve().parents[3]))
tool = root / "tools" / "bundle-plugins.py"
# The app's name and version, as the build has them: project(<name> VERSION <version>) in the top CMakeLists.txt.
cmake = (root / "CMakeLists.txt").read_text()
name, version = re.search(r"^project\((\S+) VERSION (\S+)", cmake, re.M).groups()
display_name = re.search(r'^set\(APP_DISPLAY_NAME "([^"]+)"\)$', cmake, re.M)[1]
app_id = re.search(r'^set\(APP_INFO_ID "([^"]+)"\)$', cmake, re.M)[1]
failures = []


def elf(e_type=3, machine=40, flags=0x05000200, cls=1, tag=b"") -> bytes:
    head = b"\x7fELF" + bytes([cls, 1, 1, 0]) + bytes(8)
    head += struct.pack("<HHIIIII", e_type, machine, 1, 0, 0, 0, flags)
    return head + bytes(52 - len(head)) + tag


def make_zip(members) -> bytes:
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as z:
        for member in members:
            path, body = member[0], member[1]
            info = zipfile.ZipInfo(path, (2026, 1, 1, 0, 0, 0))
            if len(member) > 2:
                info.external_attr = member[2] << 16
            z.writestr(info, body)
    return buf.getvalue()


def sha(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def app_elf(note_version=version, note=True, tag=b"app", note_id=app_id) -> bytes:
    """A stand-in for the unit build: an ARM EABI5 soft-float executable with one PT_NOTE segment holding the app-info
    note (tools/gen/gen_app_info.py's layout) with a 16 x 16 icon."""
    desc = (b"AINF" + struct.pack("<HH", 1, 128) + display_name.encode().ljust(48, b"\0")
            + note_version.encode().ljust(24, b"\0") + note_id.encode().ljust(40, b"\0")
            + struct.pack("<HHI", 16, 16, 1) + bytes(16 * 16 * 4))
    body = struct.pack("<III", 8, len(desc), 1) + b"APPINFO\0" + desc
    head = b"\x7fELF" + bytes([1, 1, 1, 0]) + bytes(8)
    head += struct.pack("<HHIIIIIHHHHHH", 2, 40, 1, 0, 52, 0, 0x05000200, 52, 32, 1 if note else 0, 0, 0, 0)
    ph = struct.pack("<8I", 4, 84, 0, 0, len(body), len(body), 4, 4)
    return head + ph + body + tag


ALPHA = elf(tag=b"alpha")
BETA = elf(tag=b"beta")
APP = app_elf()


def plugin_zip(clap=ALPHA, plugin="Alpha", extra=()):
    return make_zip([(f"old-data/old/Plugins/{plugin}.clap", clap), (f"old-data/{plugin}-docs/LICENSE.txt", b"text"),
                     *extra])


def run(zips, pins=None, app=APP, out_name="stick.zip"):
    """zips: list of (plugin, zip bytes, clap bytes). Returns (returncode, output bytes or None, stdout + stderr)."""
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        (d / "zips").mkdir()
        rows = []
        for i, (plugin, data, clap) in enumerate(zips):
            (d / "zips" / f"{i}.zip").write_bytes(data)
            rows.append("\t".join([plugin, "1.0", "owner/repo", "v1", str(100 + i), sha(data), sha(clap)]))
        (d / "pins.tsv").write_text(pins if pins is not None else "# test\n" + "\n".join(rows) + "\n")
        (d / "app").write_bytes(app)
        out = d / "out" / out_name
        r = subprocess.run([sys.executable, str(tool), "--app", str(d / "app"), "--out", str(out), "--pins",
                            str(d / "pins.tsv"), "--cache", str(d / "cache"), "--from", str(d / "zips"), "--offline"],
                           capture_output=True, text=True, env={**os.environ, "SOURCE_DATE_EPOCH": "1767225600"})
        leftovers = [p.name for p in (d / "out").glob("*")] if (d / "out").exists() else []
        return r.returncode, (out.read_bytes() if out.exists() else None), r.stdout + r.stderr, leftovers


def expect_refused(label, code, out, text, leftovers, want=1):
    if code != want or out is not None or leftovers:
        failures.append(f"{label}: want exit {want} and nothing written, got {code}, files {leftovers}: {text.strip()}")


GAMMA = elf(tag=b"gamma")


def shared_zip(clap=GAMMA, plugin="Gamma", extra=()):
    return make_zip([(f"Plugins/{plugin}.clap", clap), (f"Plugins/{plugin}-docs/LICENSE.txt", b"text"), *extra])


# A good run: the old-data/old/Plugins/ layout moves to the shared Plugins/, docs beside it, a root folder stays; a
# ZIP laid out for Plugins/ keeps its paths.
good = [("Alpha", plugin_zip(extra=[("Alpha/README.md", b"readme")]), ALPHA),
        ("Beta", plugin_zip(BETA, "Beta"), BETA), ("Gamma", shared_zip(), GAMMA)]
code, out, text, _ = run(good)
if code != 0 or out is None:
    failures.append(f"good run: exit {code}: {text.strip()}")
else:
    with zipfile.ZipFile(io.BytesIO(out)) as z:
        names = set(z.namelist())
        want = {name, "Plugins/Alpha.clap", "Plugins/Beta.clap", "Plugins/Gamma.clap", "Plugins/Alpha-docs/LICENSE.txt",
                "Plugins/Beta-docs/LICENSE.txt", "Plugins/Gamma-docs/LICENSE.txt", "Alpha/README.md",
                f"{name}-data/{name}-docs/PLUGINS.txt", f"{name}-data/{name}-docs/INSTALL.txt",
                f"{name}-data/{name}-docs/LICENSE", f"{name}-data/{name}-docs/LICENSING.md",
                f"{name}-data/{name}-docs/THIRD_PARTY.md",
                f"{name}-data/{name}-docs/CLAP-LICENSE.txt", f"{name}-data/{name}-docs/LICENSE-hdslave-plugins.txt"}
        if names != want:
            failures.append(f"good run: files {sorted(names ^ want)} differ from the expected layout")
        else:
            licence = (root / "LICENSE-hdslave-plugins.txt").read_bytes()
            if z.read(f"{name}-data/{name}-docs/LICENSE-hdslave-plugins.txt") != licence:
                failures.append("the stick package must carry the full hdslave plug-in license")
            if z.read("Plugins/Alpha.clap") != ALPHA or z.read("Plugins/Gamma.clap") != GAMMA or z.read(name) != APP:
                failures.append("good run: a plug-in or the app changed on the way")
            listing = z.read(f"{name}-data/{name}-docs/PLUGINS.txt").decode()
            if ("Alpha 1.0" not in listing or sha(BETA) not in listing or "Alpha/" not in listing
                    or "Plugins/Gamma-docs/" not in listing):
                failures.append("good run: PLUGINS.txt does not list the plug-ins, their hashes and docs")
            install = z.read(f"{name}-data/{name}-docs/INSTALL.txt").decode()
            if "Plugins/ at the stick's root" not in install or "Presets/Plugins/" not in install:
                failures.append("good run: INSTALL.txt does not name the shared Plugins/ and Presets/Plugins/ folders")
            if not install.startswith(f"{display_name} {version} for the SP-16"):
                failures.append(f"good run: INSTALL.txt does not name {display_name} {version}")
            if (z.getinfo(name).external_attr >> 16) & 0o777 != 0o755:
                failures.append("good run: the app is not executable in the ZIP")
            # Reproducible: sorted entries, each stamped with SOURCE_DATE_EPOCH (1767225600 = 2026-01-01 00:00:00 UTC).
            if z.namelist() != sorted(z.namelist()) or {i.date_time for i in z.infolist()} != {(2026, 1, 1, 0, 0, 0)}:
                failures.append("good run: the entries are not sorted or not stamped with SOURCE_DATE_EPOCH")
    again = run(good)[1]
    if again != out:
        failures.append("good run: a second run wrote a different ZIP")

# Hashes.
code, out, text, left = run([("Alpha", plugin_zip(), ALPHA)], pins="Alpha\t1.0\towner/repo\tv1\t1\t" + "0" * 64
                            + "\t" + sha(ALPHA) + "\n")
expect_refused("ZIP SHA-256 not found offline", code, out, text, left)
code, out, text, left = run([("Alpha", plugin_zip(), BETA)])
expect_refused(".clap SHA-256 differs", code, out, text, left)

# Objects.
for label, clap in (("64-bit", elf(cls=2)), ("x86", elf(machine=3)), ("hard-float", elf(flags=0x05000400)),
                    ("old EABI", elf(flags=0x04000000)), ("not ELF", b"#!/bin/sh\n" + bytes(60))):
    code, out, text, left = run([("Alpha", plugin_zip(clap), clap)])
    expect_refused(f".clap {label}", code, out, text, left)
code, out, text, left = run(good, app=elf(machine=183))
expect_refused("app not ARM", code, out, text, left)
code, out, text, left = run(good, app=elf(flags=0x05000400, e_type=2))
expect_refused("app hard-float", code, out, text, left)
code, out, text, left = run(good, app=app_elf(note=False))
expect_refused("app without an app-info note", code, out, text, left)
code, out, text, left = run(good, app=app_elf(note_id="org.freesp16.app"))
expect_refused("same version from the previous app", code, out, text, left)
code, out, text, left = run(good, app=app_elf(note_version=version + ".1"))
expect_refused("app whose note names another version", code, out, text, left)

# Paths.
for label, extra in (("..", ("old-data/../escape.txt", b"x")), ("absolute", ("/etc/x", b"x")),
                     ("root file", ("autoexec.bin", b"x")), ("apps/", ("apps/thing", b"x")),
                     ("app's projects", ("old-data/old/Projects/p.sixteen", b"x")),
                     ("app's settings", ("old-data/old/System/preferences.json", b"x")),
                     ("over the app", (f"{name}/x", b"x")),
                     ("second .clap", ("old-data/old/Plugins/Other.clap", ALPHA)),
                     ("second .clap, shared layout", ("Plugins/Other.clap", ALPHA)),
                     ("second .clap in a folder of Plugins/", ("Plugins/Alpha-docs/x.clap", ALPHA)),
                     ("the users' presets", ("Presets/Plugins/abc/p-Lead.preset", b"x")),
                     (".clap outside Plugins", ("old-data/Alpha-docs/x.clap", ALPHA)),
                     ("link", ("old-data/Alpha-docs/link", b"/etc/passwd", 0o120777))):
    code, out, text, left = run([("Alpha", plugin_zip(extra=[extra]), ALPHA)])
    expect_refused(f"member {label}", code, out, text, left)
code, out, text, left = run([("Alpha", plugin_zip(), ALPHA),
                             ("Beta", make_zip([("old-data/old/Plugins/Beta.clap", BETA),
                                                ("old-data/Alpha-docs/LICENSE.txt", b"other")]), BETA)])
expect_refused("two plug-ins writing one file", code, out, text, left)
code, out, text, left = run([("Alpha", plugin_zip(), ALPHA),
                             ("Gamma", shared_zip(extra=[("Plugins/Alpha-docs/LICENSE.txt", b"other")]), GAMMA)])
expect_refused("two layouts writing one file", code, out, text, left)

# The pin list.
code, out, text, left = run([], pins="Alpha\t1.0\towner/repo\n")
expect_refused("pin list with missing columns", code, out, text, left, want=2)
code, out, text, left = run([("Alpha", plugin_zip(), ALPHA), ("Alpha", plugin_zip(), ALPHA)])
expect_refused("a plug-in pinned twice", code, out, text, left, want=2)



# The packaging step (scripts/stick-package.sh) on a stand-in unit build, offline, with the test's pins.
def package(program, pre_existing=False):
    """Returns (returncode, {file name: bytes} in the package folder, stdout + stderr)."""
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        (d / "zips").mkdir()
        rows = []
        for i, (plugin, data, clap) in enumerate(good):
            (d / "zips" / f"{i}.zip").write_bytes(data)
            rows.append("\t".join([plugin, "1.0", "owner/repo", "v1", str(100 + i), sha(data), sha(clap)]))
        (d / "pins.tsv").write_text("\n".join(rows) + "\n")
        if program is not None:
            (d / "unit").mkdir()
            (d / "unit" / name).write_bytes(program)
        if pre_existing:  # an earlier package in the folder
            (d / "pkg").mkdir()
            for f in (name, f"{name}-{version}-stick.zip", f"{name}-{version}.sha256"):
                (d / "pkg" / f).write_bytes(b"old")
        env = {**os.environ, "SOURCE_DATE_EPOCH": "1767225600", "PACKAGE_DIR": str(d / "pkg"),
               "PINS": str(d / "pins.tsv"), "PLUGINS_FROM": str(d / "zips"), "OFFLINE": "1"}
        r = subprocess.run(["bash", str(root / "scripts" / "stick-package.sh"), str(d / "unit" / name)],
                           capture_output=True, text=True, env=env)
        files = {p.name: p.read_bytes() for p in (d / "pkg").iterdir()} if (d / "pkg").exists() else {}
        return r.returncode, files, r.stdout + r.stderr


if shutil.which("bash") is None:
    print("no bash: the packaging step is not checked")
else:
    zip_name = f"{name}-{version}-stick.zip"
    code, files, text = package(APP)
    if code != 0 or set(files) != {name, zip_name, f"{name}-{version}.sha256"}:
        failures.append(f"stick-package.sh: exit {code}, files {sorted(files)}: {text.strip()}")
    else:
        if files[name] != APP or files[zip_name] != run(good)[1]:
            failures.append("stick-package.sh: the program or the ZIP is not the bundler's")
        sums = dict(reversed(line.split()) for line in files[f"{name}-{version}.sha256"].decode().splitlines())
        if sums != {name: sha(APP), zip_name: sha(files[zip_name])}:
            failures.append(f"stick-package.sh: the SHA-256 list is wrong: {sums}")
    code, files, text = package(None)
    if code != 1 or files:
        failures.append(f"stick-package.sh, no unit build: want exit 1, nothing written; got {code}, {sorted(files)}")
    code, files, text = package(app_elf(note_version=version + ".1"), pre_existing=True)
    if code != 1 or files:
        failures.append(f"stick-package.sh on a stale build: want exit 1, no package left; got {code}, {sorted(files)}")

# The shipped pins (tools/bundled-plugins.tsv) are well formed: the bundler lists one line a pinned plug-in.
shipped = root / "tools" / "bundled-plugins.tsv"
rows = [l for l in shipped.read_text(encoding="utf-8").splitlines() if l.strip() and not l.lstrip().startswith("#")]
r = subprocess.run([sys.executable, str(tool), "--list", "--pins", str(shipped)], capture_output=True, text=True)
listed = r.stdout.splitlines()
if r.returncode != 0 or [l.split("\t")[0] for l in listed] != [l.split("\t")[0] for l in rows]:
    failures.append(f"tools/bundled-plugins.tsv: --list exit {r.returncode}, {listed}: {r.stderr.strip()}")

for f in failures:
    print("FAIL", f)
print(f"bundle-plugins: {len(failures)} failure(s)")
sys.exit(1 if failures else 0)
