#!/usr/bin/env python3
"""The Linux packaging files (plan §13.2 "Packaging"): the .desktop file and the udev rule example pass their
validators (when installed), and packaging/linux/make-appdir.sh lays out an AppDir whose AppRun starts the program."""
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

root = pathlib.Path(os.environ.get("APP_SOURCE_DIR", pathlib.Path(__file__).resolve().parents[3]))
build = pathlib.Path(os.environ.get("APP_BINARY_DIR", root / "build" / "linux-clang"))
packaging = root / "packaging" / "linux"
failures = []

desktop = packaging / "driftos.desktop"
if shutil.which("desktop-file-validate"):
    r = subprocess.run(["desktop-file-validate", str(desktop)], capture_output=True, text=True)
    if r.returncode != 0 or r.stdout.strip():
        failures.append(f"desktop-file-validate: {r.stdout}{r.stderr}")
entries = dict(line.split("=", 1) for line in desktop.read_text(encoding="utf-8").splitlines() if "=" in line)
expected_entries = {"Name": "DriftOS", "Exec": "driftos", "Icon": "driftos", "StartupWMClass": "driftos"}
for key, expected in expected_entries.items():
    if entries.get(key) != expected:
        failures.append(f"the .desktop file must set {key}={expected}")

rules = packaging / "70-driftos-midi.rules"
if shutil.which("udevadm") and subprocess.run(["udevadm", "verify", "--help"], capture_output=True).returncode == 0:
    r = subprocess.run(["udevadm", "verify", str(rules)], capture_output=True, text=True)
    if r.returncode != 0:
        failures.append(f"udevadm verify: {r.stdout}{r.stderr}")

program = build / "src" / "app" / "driftos"
if not program.exists():
    print("the app is not built: AppDir check skipped")
    if failures:
        print("\n".join(failures))
        sys.exit(1)
    sys.exit(77)

with tempfile.TemporaryDirectory() as d:
    appdir = pathlib.Path(d) / "driftos.AppDir"
    r = subprocess.run(["sh", str(packaging / "make-appdir.sh"), str(build), str(appdir)], capture_output=True,
                       text=True)
    if r.returncode != 0:
        failures.append(f"make-appdir.sh failed: {r.stderr}")
    else:
        for rel in ["AppRun", "driftos.desktop", "driftos.png", "usr/bin/driftos",
                    "usr/share/applications/driftos.desktop", "usr/share/icons/hicolor/512x512/apps/driftos.png",
                    "usr/share/driftos/resources/atlas", "usr/share/driftos/resources/controllers",
                    "usr/share/doc/driftos/LICENSE", "usr/share/doc/driftos/LICENSING.md",
                    "usr/share/doc/driftos/THIRD_PARTY.md", "usr/share/doc/driftos/CLAP-LICENSE.txt",
                    "usr/share/doc/driftos/ZLIB-LICENSE.txt", "usr/share/doc/driftos/FDLIBM-LICENSE.txt",
                    "usr/share/doc/driftos/VMPC2000XL-LICENSE.txt"]:
            if not (appdir / rel).exists():
                failures.append(f"AppDir lacks {rel}")
        if (appdir / "usr/share/driftos/resources/film").exists():
            failures.append("AppDir includes the archived boot film")
        if not os.access(appdir / "AppRun", os.X_OK):
            failures.append("AppRun is not executable")
        r = subprocess.run([str(appdir / "AppRun"), "--help"], capture_output=True, text=True, timeout=30)
        if r.returncode != 0 or "audio_device" not in r.stdout:
            failures.append(f"AppRun --help: exit {r.returncode}, {r.stderr}")

if failures:
    print("\n".join(failures))
    sys.exit(1)
print("ok")
