#!/usr/bin/env python3
"""Create the SP-16 stick ZIP from the app executable and its open-source notices."""
from __future__ import annotations

import argparse
import hashlib
import os
import pathlib
import re
import struct
import subprocess
import sys
import tempfile
import time
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
EF_ARM_EABI_VER5 = 0x05000000
EF_ARM_ABI_FLOAT_HARD = 0x400
PROJECT = re.compile(r"^\s*project\(\s*([a-z][a-z0-9-]*)\s+VERSION\s+([0-9][0-9A-Za-z.+-]*)", re.M)


class Refused(Exception):
    pass


def identity() -> dict:
    """The app's name and version: project(<name> VERSION <version>) in the top CMakeLists.txt, which the build passes
    to the app-info note and UTILITY > INFORMATION."""
    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    project = PROJECT.search(cmake)
    display = re.search(r'^set\(APP_DISPLAY_NAME "([^"]+)"\)$', cmake, re.M)
    app_id = re.search(r'^set\(APP_INFO_ID "([^"]+)"\)$', cmake, re.M)
    if not (project and display and app_id):
        print("stick-package: incomplete application identity in CMakeLists.txt", file=sys.stderr)
        raise SystemExit(2)
    name, version = project.groups()
    return {"NAME": name, "DISPLAY_NAME": display[1], "VERSION": version, "APP_ID": app_id[1]}


def check_arm(data: bytes, what: str) -> None:
    if len(data) < 52 or data[:4] != b"\x7fELF":
        raise Refused(f"{what}: not an ELF file")
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    (e_flags,) = struct.unpack_from("<I", data, 36)
    if data[4] != 1 or data[5] != 1 or e_machine != 40:
        raise Refused(f"{what}: not 32-bit little-endian ARM")
    if e_type not in (2, 3):
        raise Refused(f"{what}: ELF type {e_type}, want an executable or PIE")
    if e_flags & 0xFF000000 != EF_ARM_EABI_VER5 or e_flags & EF_ARM_ABI_FLOAT_HARD:
        raise Refused(f"{what}: ELF flags {e_flags:#x}, want EABI5 soft-float (the instrument's ABI)")


def check_app_info(app: pathlib.Path, ident: dict) -> None:
    """The app-info note, read as the boot menu reads it (tools/gen/gen_app_info.py --check), must match the project identity and version."""
    run = subprocess.run([sys.executable, str(ROOT / "tools" / "gen" / "gen_app_info.py"), "--check", str(app)],
                         capture_output=True, text=True)
    # The first line names the app (with ", first-frame receipt" for an app that sends it); the icon's hash follows.
    lines = run.stdout.strip().splitlines()
    m = re.fullmatch(r"app-info: (.*) (\S+) \((\S+)\), icon \d+ x \d+(?:, first-frame receipt)?",
                     lines[0] if lines else "")
    if run.returncode != 0 or not m:
        raise Refused(f"{app}: no readable app-info note ({(run.stderr or run.stdout).strip()})")
    expected = (ident["DISPLAY_NAME"], ident["VERSION"], ident["APP_ID"])
    if m.groups() != expected:
        raise Refused(f"{app}: app-info says {m[1]} {m[2]} ({m[3]}), expected "
                      f"{expected[0]} {expected[1]} ({expected[2]}): rebuild it (scripts/unit-build.sh)")


def stamp() -> tuple[int, ...]:
    epoch = os.environ.get("SOURCE_DATE_EPOCH")
    if not epoch:
        try:
            epoch = subprocess.run(["git", "-C", str(ROOT), "log", "-1", "--format=%ct"], capture_output=True,
                                   text=True, check=True).stdout.strip()
        except (OSError, subprocess.CalledProcessError):
            epoch = "315532800"
    t = time.gmtime(max(int(epoch), 315532800))  # ZIP times start in 1980
    return (t.tm_year, t.tm_mon, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec - t.tm_sec % 2)



# The package has a fixed set of files. Build inputs and third-party plug-ins belong in their own distributions.
NOTICES = {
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


def install_text(ident: dict) -> str:
    name, display, version = ident["NAME"], ident["DISPLAY_NAME"], ident["VERSION"]
    return f"""{display} {version} for the SP-16 (armel, glibc 2.13).

Unzip this archive at the root of a FAT32 USB stick containing the separate boot menu's autoexec.bin.
Keep the executable named {name}. Start the SP-16, wait for the stock application to reach its home
screen, then insert the stick and select {display}.

The app stores its projects, samples, and settings under {name}-data/. For optional boot-menu settings,
put key=value lines in {name}.conf. Install compatible CLAP plug-ins in the stick-root Plugins/
directory. Plug-in user presets are stored in Presets/Plugins/.

Build instructions, migration help, and corresponding source:
https://github.com/hdslave/hdslaveOS-SP16/releases/tag/v{version}
"""


def build(app_path: pathlib.Path, directory: pathlib.Path, ident: dict) -> None:
    app = app_path.read_bytes()
    check_arm(app, str(app_path))
    check_app_info(app_path, ident)
    name = ident["NAME"]
    docs = f"{name}-data/{name}-docs"
    files = {name: (app, 0o755), f"{docs}/INSTALL.txt": (install_text(ident).encode(), 0o644)}
    for path, source in NOTICES.items():
        files[f"{docs}/{path}"] = ((ROOT / source).read_bytes(), 0o644)

    when = stamp()
    stem = f"{name}-{ident['VERSION']}"
    zip_name = f"{stem}-stick.zip"
    checksum_name = f"{stem}.sha256"
    directory.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=directory) as staging:
        staged = pathlib.Path(staging)
        executable = staged / name
        executable.write_bytes(app)
        executable.chmod(0o755)
        with zipfile.ZipFile(staged / zip_name, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for path, (body, mode) in sorted(files.items()):
                info = zipfile.ZipInfo(path, when)
                info.create_system = 3
                info.external_attr = (0o100000 | mode) << 16
                info.compress_type = zipfile.ZIP_DEFLATED
                z.writestr(info, body, compresslevel=9)
        sums = [f"{hashlib.sha256((staged / item).read_bytes()).hexdigest()}  {item}\n" for item in (name, zip_name)]
        (staged / checksum_name).write_text("".join(sums), encoding="utf-8")
        for item in (name, zip_name, checksum_name):
            (staged / item).replace(directory / item)
    print(f"{directory / zip_name}: {len(files)} files")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("program", nargs="?", type=pathlib.Path, help="unit build of the app")
    parser.add_argument("--identity", action="store_true", help="print the app's executable name and version")
    args = parser.parse_args()
    ident = identity()
    if args.identity:
        print(ident["NAME"], ident["VERSION"])
        return 0
    program = args.program or ROOT / "deliverables" / "unit-armel" / ident["NAME"]
    directory = pathlib.Path(os.environ.get("PACKAGE_DIR") or ROOT / "deliverables" / "package")
    try:
        build(program, directory, ident)
    except (Refused, OSError) as error:
        print(f"stick-package: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
