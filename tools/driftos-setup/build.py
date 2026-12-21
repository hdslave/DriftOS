"""Build native setup binaries on each release runner."""
from pathlib import Path
import argparse
import platform
import shutil
import subprocess
import sys
import tempfile

from make_icon import icon

ROOT = Path(__file__).resolve().parent
DEST = ROOT.parent.parent / "deliverables" / "setup"


def run(args, *, timeout=None):
    subprocess.run([str(x) for x in args], check=True, timeout=timeout)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Package DriftOS Setup")
    parser.add_argument("--universal-mac", action="store_true", help="Build one Mac app for both Intel and Apple Silicon; requires universal2 Python")
    args = parser.parse_args()
    DEST.mkdir(parents=True, exist_ok=True)
    arch = {"arm64": "arm64", "aarch64": "arm64", "AMD64": "x64", "x86_64": "x64"}[platform.machine()]
    name = "DriftOS Setup"
    mac, win = sys.platform == "darwin", sys.platform == "win32"
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        dist = tmp / "dist"
        flags = []
        if mac or win:
            icon_file = tmp / ("driftos.icns" if mac else "driftos.ico")
            icon(icon_file, mac)
            flags += ["--icon", icon_file]
        if args.universal_mac:
            if not mac:
                parser.error("--universal-mac requires macOS")
            flags += ["--target-arch", "universal2"]
            arch = "universal"
        run([sys.executable, "-m", "PyInstaller", "--noconfirm", "--clean",
             "--windowed", "--onedir" if mac else "--onefile", "--name", name,
             "--distpath", dist, "--workpath", tmp / "build", "--specpath", tmp,
             "--collect-data", "certifi", *flags,
             *(["--osx-bundle-identifier", "com.hdslave.driftos.setup"] if mac else []),
             ROOT / "setup_app.py"])
        if mac:
            app = dist / (name + ".app")
            exe = app / "Contents/MacOS" / name
            run([exe, "--smoke-test"])
            if args.universal_mac:
                slices = subprocess.check_output(["lipo", "-archs", exe], text=True).split()
                if set(slices) != {"arm64", "x86_64"}:
                    raise RuntimeError("Universal build does not contain both Mac architectures")
                # Test both on Apple Silicon with Rosetta available; do not silently claim Intel testing.
                if platform.machine() == "arm64" and subprocess.run(["arch", "-x86_64", "/usr/bin/true"], capture_output=True).returncode == 0:
                    run(["arch", "-x86_64", exe, "--smoke-test"])
            run(["ditto", "-c", "-k", "--sequesterRsrc", "--keepParent", app,
                 DEST / f"DriftOS-Setup-macOS-{arch}.zip"])
        elif win:
            exe = dist / (name + ".exe")
            run([exe, "--smoke-test"], timeout=45)
            shutil.copy2(exe, DEST / f"DriftOS-Setup-Windows-{arch}.exe")
        else:
            elf = dist / name
            run(["xvfb-run", "-a", elf, "--smoke-test"])
            shutil.make_archive(str(DEST / f"DriftOS-Setup-Linux-{arch}"),
                                "gztar", root_dir=dist, base_dir=name)
