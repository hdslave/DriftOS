#!/usr/bin/env python3
"""Create the SP-16 stick ZIP from the app and pinned CLAP releases."""
from __future__ import annotations

import argparse
import hashlib
import io
import os
import pathlib
import re
import stat
import string
import struct
import subprocess
import sys
import tempfile
import time
from urllib.request import Request, urlopen
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
EF_ARM_EABI_VER5 = 0x05000000
EF_ARM_ABI_FLOAT_HARD = 0x400
PIN_COLUMNS = ("plugin", "version", "repository", "tag", "asset", "zip_sha256", "clap_sha256")
PLUGIN_DOCS = "PluginDocs"
PLUGIN_DOC_FILES = {"INSTALL.txt", "README.md", "THIRD_PARTY.md"}
MAX_RELEASE_BYTES = 200 * 1024 * 1024
PROJECT = re.compile(r"^\s*project\(\s*([a-z][a-z0-9-]*)\s+VERSION\s+([0-9][0-9A-Za-z.+-]*)", re.M)
ASCII_LOWER = str.maketrans(string.ascii_uppercase, string.ascii_lowercase)
INVALID_PATH_CHARS = frozenset('/\\:*?"<>|')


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


def check_arm(data: bytes, what: str, kinds: tuple[int, ...]) -> None:
    if len(data) < 52 or data[:4] != b"\x7fELF":
        raise Refused(f"{what}: not an ELF file")
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    (e_flags,) = struct.unpack_from("<I", data, 36)
    if data[4] != 1 or data[5] != 1 or e_machine != 40:
        raise Refused(f"{what}: not 32-bit little-endian ARM")
    if e_type not in kinds:
        raise Refused(f"{what}: unexpected ELF type {e_type}")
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


def read_pins(path: pathlib.Path) -> list[dict[str, str]]:
    pins = []
    seen = set()
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        fields = line.split("\t")
        count = len(PIN_COLUMNS)
        if len(fields) not in (count, count + 1) or any(not field for field in fields[:count]):
            raise Refused(f"{path}:{number}: expected {', '.join(PIN_COLUMNS)} and optional docs_folder")
        pin = dict(zip(PIN_COLUMNS, fields))
        docs_folder = fields[count] if len(fields) > count else ""
        if docs_folder and not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_. -]*-docs", docs_folder):
            raise Refused(f"{path}:{number}: invalid docs folder {docs_folder!r}")
        pin["docs_folder"] = docs_folder
        if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", pin["repository"]):
            raise Refused(f"{path}:{number}: invalid GitHub repository")
        if not all(re.fullmatch(r"[A-Za-z0-9_.-]+", pin[key]) for key in ("tag", "asset")):
            raise Refused(f"{path}:{number}: invalid release tag or asset")
        if any(not re.fullmatch(r"[0-9a-f]{64}", pin[key]) for key in ("zip_sha256", "clap_sha256")):
            raise Refused(f"{path}:{number}: invalid SHA-256")
        if pin["plugin"].casefold() in seen:
            raise Refused(f"{path}:{number}: repeated plug-in {pin['plugin']}")
        seen.add(pin["plugin"].casefold())
        pins.append(pin)
    if not pins:
        raise Refused(f"{path}: no bundled plug-ins")
    return pins


def fetch_release(pin: dict[str, str], local: pathlib.Path | None, cache: pathlib.Path) -> bytes:
    expected = pin["zip_sha256"]
    cached = cache / f"{expected}.zip"
    local_asset = local / pin["asset"] if local is not None else None
    source = local_asset if local_asset is not None and local_asset.is_file() else cached
    if source.is_file():
        data = source.read_bytes()
    else:
        if os.environ.get("OFFLINE") == "1":
            raise Refused(f"{pin['plugin']}: {pin['asset']} is missing from PLUGINS_FROM and the cache")
        url = f"https://github.com/{pin['repository']}/releases/download/{pin['tag']}/{pin['asset']}"
        with urlopen(Request(url, headers={"User-Agent": "hdslaveos-sp16-stick-package"}), timeout=120) as response:
            data = response.read(MAX_RELEASE_BYTES + 1)
    if len(data) > MAX_RELEASE_BYTES or hashlib.sha256(data).hexdigest() != expected:
        raise Refused(f"{pin['plugin']}: release ZIP does not match its SHA-256 pin")
    if source == cached and not cached.is_file():
        cache.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=cache) as staging:
            archive = pathlib.Path(staging) / cached.name
            archive.write_bytes(data)
            archive.replace(cached)
    return data


def check_plugin_path(info: zipfile.ZipInfo, used: dict[str, tuple[str, bool]], name: str) -> list[str]:
    path = info.orig_filename
    directory = info.is_dir()
    parts = (path[:-1] if directory else path).split("/")
    mode = stat.S_IFMT(info.external_attr >> 16) if info.create_system in (3, 19) else 0
    parents = parts if directory else parts[:-1]
    if (parts[0] not in ("Plugins", PLUGIN_DOCS) or (not directory and len(parts) < 2)
            or any(not part or part.endswith((" ", "."))
                   or any(ch in INVALID_PATH_CHARS or ord(ch) < 0x20 or ord(ch) == 0x7f for ch in part)
                   for part in parts)
            or any(part.translate(ASCII_LOWER).endswith(".clap") for part in parents)
            or mode not in (0, stat.S_IFDIR if directory else stat.S_IFREG)):
        raise Refused(f"{name}: invalid release path {path!r}")
    reserve_plugin_path(parts, directory, used, name)
    return parts


def reserve_plugin_path(parts: list[str], directory: bool, used: dict[str, tuple[str, bool]], name: str) -> None:
    for level in range(1, len(parts) + 1):
        prefix = "/".join(parts[:level])
        is_folder = directory or level < len(parts)
        key = prefix.translate(ASCII_LOWER)
        if key in used and (not is_folder or used[key] != (prefix, True)):
            raise Refused(f"{name}: duplicate package path {prefix}")
        used[key] = (prefix, is_folder)


def add_plugins(files: dict[str, tuple[bytes, int]]) -> str:
    pins = read_pins(pathlib.Path(os.environ.get("PINS") or ROOT / "tools" / "bundled-plugins.tsv"))
    local = pathlib.Path(os.environ["PLUGINS_FROM"]) if os.environ.get("PLUGINS_FROM") else None
    cache = ROOT / "build" / "plugins"
    license_text = (ROOT / "LICENSE-hdslave-plugins.txt").read_bytes()
    used = {}
    lines = ["Bundled SP-16 CLAP releases", ""]
    for pin in pins:
        name = pin["plugin"]
        docs_folder = pin["docs_folder"]
        data = fetch_release(pin, local, cache)
        clap = None
        license_path = None
        support_folder = None
        shared_docs_folder = None
        with zipfile.ZipFile(io.BytesIO(data)) as archive:
            members = []
            for info in archive.infolist():
                parts = check_plugin_path(info, used, name)
                if parts[0] == PLUGIN_DOCS and (len(parts) > 1 or not info.is_dir()):
                    if (len(parts) < (2 if info.is_dir() else 3)
                            or len(parts[1]) <= 5 or not parts[1].endswith("-docs")
                            or parts[-1].translate(ASCII_LOWER).endswith(".clap")
                            or shared_docs_folder not in (None, parts[1])):
                        raise Refused(f"{name}: expected documentation under one {PLUGIN_DOCS}/<Name>-docs/ folder")
                    shared_docs_folder = parts[1]
                if not info.is_dir():
                    members.append((info, parts))

            relocate_legacy = docs_folder and not any(parts[0] == PLUGIN_DOCS for _, parts in members)
            for info, parts in members:
                path = info.filename
                body = archive.read(info)
                if parts[0] == "Plugins":
                    if path.translate(ASCII_LOWER).endswith(".clap"):
                        if len(parts) not in (2, 3) or clap is not None:
                            raise Refused(f"{name}: expected one .clap in Plugins/ or one level below")
                        check_arm(body, path, (3,))
                        if hashlib.sha256(body).hexdigest() != pin["clap_sha256"]:
                            raise Refused(f"{name}: CLAP file does not match its SHA-256 pin")
                        clap = path
                    else:
                        if len(parts) < 3 or support_folder not in (None, parts[1]):
                            raise Refused(f"{name}: other files must be under one Plugins/<Folder>/")
                        support_folder = parts[1]
                        if relocate_legacy and support_folder == docs_folder:
                            if not ((len(parts) == 3 and parts[2] in PLUGIN_DOC_FILES)
                                    or (len(parts) > 3 and parts[2] == "licenses")):
                                raise Refused(f"{name}: unexpected file in the declared docs folder: {path}")
                            target = [PLUGIN_DOCS, *parts[1:]]
                            reserve_plugin_path(target, False, used, name)
                            path = "/".join(target)
                if parts[-1] == "LICENSE-hdslave-plugin.txt" and body == license_text:
                    license_path = path
                files[path] = (body, 0o755 if path == clap else 0o644)
        if clap is None or license_path is None:
            raise Refused(f"{name}: release must contain a CLAP binary and the hdslave Plug-in License")
        if relocate_legacy and (support_folder != docs_folder or clap.startswith(f"Plugins/{docs_folder}/")):
            raise Refused(f"{name}: expected a separate Plugins/{docs_folder}/ documentation folder")
        lines += [f"{name} {pin['version']}",
                  f"https://github.com/{pin['repository']}/releases/tag/{pin['tag']}",
                  f"{clap}  SHA-256 {pin['clap_sha256']}",
                  f"{pin['asset']}  SHA-256 {pin['zip_sha256']}", license_path, ""]
    return "\n".join(lines)


NOTICES = {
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


def install_text(ident: dict) -> str:
    name, display, version = ident["NAME"], ident["DISPLAY_NAME"], ident["VERSION"]
    return f"""{display} {version} for the SP-16 (armel, glibc 2.13).

Unzip this archive at the root of a FAT32 USB stick containing the separate boot menu's autoexec.bin.
For rear POWER shutdown, use Boot menu v1.3.0 or the matching VHS boot menu.
Keep the executable named {name}. Start the SP-16, wait for the stock application to reach its home
screen, then insert the stick and select {display}.

The app stores its projects, samples, and settings under {name}-data/. For optional boot-menu settings,
put key=value lines in {name}.conf. Anvil, Cortex Filter, Reverie, and Slink are installed in
Plugins/ by this package. Their documentation and licenses are in {PLUGIN_DOCS}/ at the root of the stick.
PLUGINS.txt lists the bundled versions and license paths.
Plug-in user presets are stored in Presets/Plugins/.

Build instructions, migration help, and corresponding source:
https://github.com/hdslave/hdslaveOS-SP16/releases/tag/v{version}
"""


def build(app_path: pathlib.Path, directory: pathlib.Path, ident: dict) -> None:
    app = app_path.read_bytes()
    check_arm(app, str(app_path), (2, 3))
    check_app_info(app_path, ident)
    name = ident["NAME"]
    docs = f"{name}-data/{name}-docs"
    files = {name: (app, 0o755), f"{docs}/INSTALL.txt": (install_text(ident).encode(), 0o644)}
    for path, source in NOTICES.items():
        files[f"{docs}/{path}"] = ((ROOT / source).read_bytes(), 0o644)

    files[f"{docs}/PLUGINS.txt"] = (add_plugins(files).encode(), 0o644)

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
    except (Refused, OSError, zipfile.BadZipFile) as error:
        print(f"stick-package: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
