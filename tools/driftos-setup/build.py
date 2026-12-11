"""Build native setup binaries on each release runner."""
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent
DEST = ROOT.parent.parent / "deliverables" / "setup"


def run(args):
    subprocess.run([str(x) for x in args], check=True)


if __name__ == "__main__":
    DEST.mkdir(parents=True, exist_ok=True)
    arch = {"arm64": "arm64", "aarch64": "arm64", "AMD64": "x64", "x86_64": "x64"}[platform.machine()]
    name = "DriftOS Setup"
    mac, win = sys.platform == "darwin", sys.platform == "win32"
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        dist = tmp / "dist"
        run([sys.executable, "-m", "PyInstaller", "--noconfirm", "--clean",
             "--windowed", "--onedir" if mac else "--onefile", "--name", name,
             "--distpath", dist, "--workpath", tmp / "build", "--specpath", tmp,
             "--collect-data", "certifi",
             *(["--osx-bundle-identifier", "com.hdslave.driftos.setup"] if mac else []),
             ROOT / "setup_app.py"])
        if mac:
            app = dist / (name + ".app")
            run([app / "Contents/MacOS" / name, "--smoke-test"])
            run(["ditto", "-c", "-k", "--sequesterRsrc", "--keepParent", app,
                 DEST / f"DriftOS-Setup-macOS-{arch}.zip"])
        elif win:
            exe = dist / (name + ".exe")
            run([exe, "--smoke-test"])
            shutil.copy2(exe, DEST / f"DriftOS-Setup-Windows-{arch}.exe")
        else:
            elf = dist / name
            run(["xvfb-run", "-a", elf, "--smoke-test"])
            shutil.make_archive(str(DEST / f"DriftOS-Setup-Linux-{arch}"),
                                "gztar", root_dir=dist, base_dir=name)
