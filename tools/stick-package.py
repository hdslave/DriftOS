#!/usr/bin/env python3
"""Create the release ZIP from the app, the launcher in boot/ and pinned CLAP releases, and the ZIP with the manuals."""
from __future__ import annotations

import argparse
import hashlib
from http.client import IncompleteRead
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
import textwrap
import time
from urllib.error import HTTPError, URLError
from urllib.parse import urlsplit
from urllib.request import Request, urlopen
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
EF_ARM_EABI_VER5 = 0x05000000
EF_ARM_ABI_FLOAT_HARD = 0x400
PIN_COLUMNS = ("plugin", "version", "repository", "tag", "asset", "zip_sha256", "clap_sha256")
BOOT_IMAGE = "autoexec.bin"
BOOT_NOTE = "autoexec.txt"  # beside it in boot/: its SHA-256 and which state of boot/ it was made from (boot/encrypt.py)
BOOT_SECTOR = 512
PLUGIN_DOCS = "PluginDocs"
PLUGIN_DOC_FILES = {"INSTALL.txt", "README.md", "THIRD_PARTY.md"}
# What is in the release ZIP (docs/release-zip.md). The launcher installs it from the stick's updates folder, and its files
# can be dragged onto an empty stick as they are. There is no manual in it: those are in a ZIP of their own.
PACKAGE_LIST = "package.txt"
APP_FOLDER = "app"          # becomes apps/driftos
PLUGIN_FOLDER = "plugins"   # goes into Plugins
LICENSES = "LICENSES.txt"
SPLASH = "splash.png"        # its start picture where a start menu does not know animation=vhs
APP_FILES = ("app.ini", LICENSES, SPLASH, "MIDI/presets.tsv", "Chords/MIDI.tsv")
LAUNCHER_NAME = "driftos"   # LAUNCHER and LAUNCHER_VERSION in boot/src/boot.h
BUNDLED_LIST = "PLUGINS.txt" # there too: their versions, releases and checksums
BUNDLED_DOCS = "plug-ins"   # in the ZIP with the manuals: a folder for each plug-in
RETIRED_COLUMNS = ("old file", "replacement", "release", "sha256")
REPOSITORY = "https://github.com/hdslave/DriftOS"
SHIPPED_COLUMNS = ("plug-in", "version", "sha256")
MAX_RELEASE_BYTES = 200 * 1024 * 1024
PROJECT = re.compile(r"^\s*project\(\s*([a-z][a-z0-9-]*)\s+VERSION\s+([0-9][0-9A-Za-z.+-]*)", re.M)
ASCII_LOWER = str.maketrans(string.ascii_uppercase, string.ascii_lowercase)
INVALID_PATH_CHARS = frozenset('/\\:*?"<>|')


class Refused(Exception):
    pass


def identity() -> dict:
    """The project identity and release suffix used in the app-info note and UTILITY > INFORMATION."""
    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    project = PROJECT.search(cmake)
    display = re.search(r'^set\(APP_DISPLAY_NAME "([^"]+)"\)$', cmake, re.M)
    app_id = re.search(r'^set\(APP_INFO_ID "([^"]+)"\)$', cmake, re.M)
    if not (project and display and app_id):
        print("stick-package: incomplete application identity in CMakeLists.txt", file=sys.stderr)
        raise SystemExit(2)
    name, version = project.groups()
    suffix = os.environ.get("SP16_RELEASE_SUFFIX", "")
    if suffix not in ("", "-alpha", "-experimental", "-fix1", "-fix2"):
        raise Refused("SP16_RELEASE_SUFFIX must be empty, -alpha, -experimental, -fix1 or -fix2")
    return {"NAME": name, "DISPLAY_NAME": display[1], "VERSION": version + suffix, "APP_ID": app_id[1]}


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
    """The app-info note, read as the boot menu reads it (tools/gen/gen_app_info.py --check), must match the project
    identity and version and carry the first-frame flag: without it the launcher takes its start animation away before
    there is a picture under it."""
    run = subprocess.run([sys.executable, str(ROOT / "tools" / "gen" / "gen_app_info.py"), "--check", str(app)],
                         capture_output=True, text=True)
    # The first line names the app (with ", first-frame receipt" for an app that sends it); the icon's hash follows.
    lines = run.stdout.strip().splitlines()
    m = re.fullmatch(r"app-info: (.*) (\S+) \((\S+)\), icon \d+ x \d+(, first-frame receipt)?",
                     lines[0] if lines else "")
    if run.returncode != 0 or not m:
        raise Refused(f"{app}: no readable app-info note ({(run.stderr or run.stdout).strip()})")
    expected = (ident["DISPLAY_NAME"], ident["VERSION"], ident["APP_ID"])
    if m.groups()[:3] != expected:
        raise Refused(f"{app}: app-info says {m[1]} {m[2]} ({m[3]}), expected "
                      f"{expected[0]} {expected[1]} ({expected[2]}): rebuild it (scripts/unit-build.sh)")
    if not m[4]:
        raise Refused(f"{app}: no first-frame receipt in its app-info note, so the launcher would end the start "
                      "animation too early (boot/README.md)")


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
        if len(fields) not in (count, count + 1, count + 2) or any(not field for field in fields[:count]):
            raise Refused(f"{path}:{number}: expected {', '.join(PIN_COLUMNS)} and optional docs_folder, licenses_sha256")
        pin = dict(zip(PIN_COLUMNS, fields))
        docs_folder = fields[count] if len(fields) > count else ""
        if docs_folder and not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_. -]*-docs", docs_folder):
            raise Refused(f"{path}:{number}: invalid docs folder {docs_folder!r}")
        pin["docs_folder"] = docs_folder
        if len(fields) == count + 2:
            if not docs_folder or not re.fullmatch(r"[0-9a-f]{64}", fields[-1]):
                raise Refused(f"{path}:{number}: LICENSES.txt requires a docs folder and SHA-256")
            pin["licenses_sha256"] = fields[-1]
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


def release_url(pin: dict[str, str], asset: str) -> str:
    return f"https://github.com/{pin['repository']}/releases/download/{pin['tag']}/{asset}"


def download_release(url: str, name: str) -> bytes:
    """Retry interrupted transfers only. Local files and SHA-256 checks stay outside this loop."""
    request = Request(url, headers={"User-Agent": "driftos-stick-package"})
    for attempt in range(3):
        try:
            with urlopen(request, timeout=120) as response:
                data = response.read(MAX_RELEASE_BYTES + 1)
                # A bounded read can return a short body without raising IncompleteRead.
                if len(data) <= MAX_RELEASE_BYTES and response.length:
                    raise IncompleteRead(data, response.length)
                return data
        except (URLError, TimeoutError, ConnectionError, IncompleteRead) as error:
            if isinstance(error, HTTPError):
                error.close()
                retry = error.code in (408, 500, 502, 503, 504)
            elif isinstance(error, URLError):
                retry = isinstance(error.reason, (TimeoutError, ConnectionError))
            else:
                retry = True
            if not retry or attempt == 2:
                raise Refused(f"{name}: download failed ({error})") from error
            print(f"stick-package: {name}: {error}, retrying", file=sys.stderr)
            time.sleep(2 ** attempt)


def fetch_release(pin: dict[str, str], local: pathlib.Path | None, cache: pathlib.Path, *, asset: str = "asset",
                  digest: str = "zip_sha256", what: str = "release ZIP", local_from: str = "PLUGINS_FROM") -> bytes:
    """One pinned release file: from the local folder, else the verified cache, else its GitHub release."""
    name = pin[asset]
    expected = pin[digest]
    cached = cache / f"{expected}{pathlib.PurePosixPath(name).suffix}"
    local_asset = local / name if local is not None else None
    source = local_asset if local_asset is not None and local_asset.is_file() else cached
    if source.is_file():
        data = source.read_bytes()
    else:
        if os.environ.get("OFFLINE") == "1":
            raise Refused(f"{pin['plugin']}: {name} is missing from {local_from} and the cache")
        data = download_release(release_url(pin, name), name)
    if len(data) > MAX_RELEASE_BYTES or hashlib.sha256(data).hexdigest() != expected:
        raise Refused(f"{pin['plugin']}: {what} does not match its SHA-256 pin")
    if source == cached and not cached.is_file():
        cache.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=cache) as staging:
            archive = pathlib.Path(staging) / cached.name
            archive.write_bytes(data)
            archive.replace(cached)
    return data


def is_dragged_form(archive: zipfile.ZipFile) -> bool:
    """Whether a release ZIP is made for updates/: <File>.clap and LICENSES.txt, or the same with documents in <Folder>/docs/
    as in releases up to December 2026 (sp16plugins SPEC 2.5). Older ones unzip at the root of the stick, under Plugins/
    and PluginDocs/."""
    return not {info.orig_filename.split("/")[0] for info in archive.infolist()} & {"Plugins", PLUGIN_DOCS}


def check_plugin_path(info: zipfile.ZipInfo, used: dict[str, tuple[str, bool]], name: str,
                      dragged: bool = False, licenses_folder: str = "") -> list[str]:
    """The member's place under Plugins/ or PluginDocs/. In the dragged form <Folder>/docs/ becomes
    PluginDocs/<Folder>-docs/, and a LICENSES.txt beside the .clap goes into `licenses_folder` there."""
    path = info.orig_filename
    directory = info.is_dir()
    parts = (path[:-1] if directory else path).split("/")
    if dragged:
        if len(parts) > (1 if directory else 2) and parts[1] == "docs":
            parts = [PLUGIN_DOCS, f"{parts[0]}-docs", *parts[2:]]
        elif path == "LICENSES.txt":
            parts = [PLUGIN_DOCS, licenses_folder, path]
        else:
            parts = ["Plugins", *parts]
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


def bundled_docs_path(path: str, plugin: str) -> str | None:
    """Where a plug-in's document goes in the ZIP with the manuals: plug-ins/<plug-in>/, None for one that is left out. An
    INSTALL.txt says how to add the plug-in to a stick, which is done here, and to another place."""
    parts = path.split("/")
    if parts[0] != PLUGIN_DOCS:
        return path
    return None if parts[2:] == ["INSTALL.txt"] else "/".join([BUNDLED_DOCS, plugin, *parts[2:]])


def reserve_plugin_path(parts: list[str], directory: bool, used: dict[str, tuple[str, bool]], name: str) -> None:
    for level in range(1, len(parts) + 1):
        prefix = "/".join(parts[:level])
        is_folder = directory or level < len(parts)
        key = prefix.translate(ASCII_LOWER)
        if key in used and (not is_folder or used[key] != (prefix, True)):
            raise Refused(f"{name}: duplicate package path {prefix}")
        used[key] = (prefix, is_folder)


def add_plugins(files: dict[str, tuple[bytes, int]], pins: list[dict[str, str]]) -> str:
    local = pathlib.Path(os.environ["PLUGINS_FROM"]) if os.environ.get("PLUGINS_FROM") else None
    cache = ROOT / "build" / "plugins"
    license_text = (ROOT / "LICENSE-hdslave-plugins.txt").read_bytes()
    used = {}
    table, lines = [], []
    for pin in pins:
        name = pin["plugin"]
        docs_folder = pin["docs_folder"]
        licenses_sha = pin.get("licenses_sha256")
        required = f"{PLUGIN_DOCS}/{docs_folder}/LICENSES.txt" if licenses_sha else "the hdslave Plug-in License"
        data = fetch_release(pin, local, cache)
        clap = None
        license_path = None
        support_folder = None
        shared_docs_folder = None
        with zipfile.ZipFile(io.BytesIO(data)) as archive:
            members = []
            dragged = is_dragged_form(archive)
            tops = {info.orig_filename.split("/")[0] for info in archive.infolist() if "/" in info.orig_filename}
            if dragged and len(tops) > 1:
                raise Refused(f"{name}: other files must be under one folder, not {', '.join(sorted(tops))}")
            for info in archive.infolist():
                if dragged and info.orig_filename == PACKAGE_LIST:
                    continue  # for the launcher, when the plug-in is installed by itself
                parts = check_plugin_path(info, used, name, dragged,
                                          docs_folder or f"{next(iter(tops), name.replace(' ', ''))}-docs")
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
                path = "/".join(parts)
                body = archive.read(info)
                if parts[0] == "Plugins":
                    if path.translate(ASCII_LOWER).endswith(".clap"):
                        if len(parts) not in ((2,) if dragged else (2, 3)) or clap is not None:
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
                if licenses_sha and path == required:
                    if hashlib.sha256(body).hexdigest() != licenses_sha:
                        raise Refused(f"{name}: LICENSES.txt does not match its SHA-256 pin")
                    license_path = path
                elif not licenses_sha and parts[-1] == "LICENSE-hdslave-plugin.txt" and body == license_text:
                    license_path = path
                elif not licenses_sha and license_path is None and parts[-1] == "LICENSES.txt" and license_text in body:
                    license_path = path
                elif not licenses_sha and license_path is None and parts[-1] == "LICENSE.txt" and body == license_text:
                    license_path = path
                if target := bundled_docs_path(path, name):
                    files[target] = (body, 0o755 if path == clap else 0o644)
        if clap is None or license_path is None:
            raise Refused(f"{name}: release must contain a CLAP binary and {required}")
        if relocate_legacy and (support_folder != docs_folder or clap.startswith(f"Plugins/{docs_folder}/")):
            raise Refused(f"{name}: expected a separate Plugins/{docs_folder}/ documentation folder")
        table.append(f"{name:<15}{clap.rsplit('/', 1)[1]:<20}{pin['version']}")
        lines += ["", f"{name} {pin['version']}",
                  f"https://github.com/{pin['repository']}/releases/tag/{pin['tag']}",
                  f"Plugins/{clap.rsplit('/', 1)[1]}  SHA-256 {pin['clap_sha256']}",
                  f"{pin['asset']}  SHA-256 {pin['zip_sha256']}", bundled_docs_path(license_path, name)]
    head = [f"The plug-ins that come with DriftOS, in Plugins on the stick. Their documents are in {BUNDLED_DOCS}.",
            "A manual that is not there is on the plug-in's release page.",
            "", f"{'Plug-in':<15}{'File':<20}Version", *table, "", "", "RELEASES, CHECKSUMS AND LICENSES"]
    return "\n".join([*head, *lines, ""])


def read_table(path: pathlib.Path, columns: tuple[str, ...]) -> list[list[str]]:
    rows = []
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        rows.append(line.split("\t"))
        if len(rows[-1]) != len(columns) or not re.fullmatch(r"[0-9a-f]{64}", rows[-1][-1]):
            raise Refused(f"{path}:{number}: expected {', '.join(columns)}")
    return rows


def check_retired(path: pathlib.Path, files: dict[str, tuple[bytes, int]]) -> list[list[str]]:
    """A plug-in with a new file name must not be bundled under both names (retired-plugins.tsv)."""
    rows = read_table(path, RETIRED_COLUMNS)
    for old, replacement, *_ in rows:
        if old in files and replacement in files:
            raise Refused(f"{old} is bundled beside its replacement {replacement}")
    return rows


def single_files(files: dict[str, tuple[bytes, int]], pins: list[dict[str, str]]) -> dict[str, tuple[bytes, int]]:
    """The bundled plug-ins as plugins/<File>.clap: only plug-in files, no folder of a plug-in's own."""
    out = {}
    claps = {hashlib.sha256(body).hexdigest(): path for path, (body, _) in files.items()
             if path.startswith("Plugins/") and path.translate(ASCII_LOWER).endswith(".clap")}
    others = [path for path in files if path.startswith("Plugins/") and path not in claps.values()]
    if others:
        raise Refused(f"{others[0]}: a bundled plug-in must be one .clap file, without a folder beside it in Plugins")
    for pin in pins:
        path = claps[pin["clap_sha256"]]
        target = f"{PLUGIN_FOLDER}/{path.rsplit('/', 1)[1]}"
        if target in out:
            raise Refused(f"{pin['plugin']}: {target} is bundled twice")
        out[target] = files[path]
    return out


def earlier_plugins(pins: list[dict[str, str]], plugins: dict[str, tuple[bytes, int]], retired: list[list[str]],
                    shipped: list[list[str]], *, complete: bool = True) -> dict[str, list[tuple[str, str]]]:
    """For each plug-in file the (SHA-256, file name) of every copy that an earlier ZIP brought: the launcher replaces
    those, and leaves any other file with the name as the user's own. `complete` refuses a pin that `shipped` lacks: a
    later update could not replace that version."""
    paths = {hashlib.sha256(body).hexdigest(): path for path, (body, _) in plugins.items()}
    earlier = {}
    for pin in pins:
        path = paths[pin["clap_sha256"]]
        versions = [sha for plugin, _, sha in shipped if plugin == pin["plugin"]]
        if complete and pin["clap_sha256"] not in versions:
            raise Refused(f"{pin['plugin']} {pin['version']}: add its line to tools/shipped-plugins.tsv, so that a later "
                          "update can replace it on a stick")
        earlier[path] = [(sha, path) for sha in versions if sha != pin["clap_sha256"]]
        earlier[path] += [(row[-1], f"{PLUGIN_FOLDER}/{row[0].removeprefix('Plugins/')}") for row in retired
                          if row[1] == f"Plugins/{path.rsplit('/', 1)[1]}"]
    return earlier


def package_list(ident: dict, files: dict[str, tuple[bytes, int]], earlier: dict[str, list[tuple[str, str]]]) -> str:
    """package.txt, by which the launcher knows the ZIP and checks every file of it (docs/release-zip.md)."""
    name, display, version = ident["NAME"], ident["DISPLAY_NAME"], ident["VERSION"]
    lines = [f"# {display} {version} for the Pioneer DJ TORAIZ SP-16",
             "# Stick in use: put the ZIP in the folder updates on it, as it is. Do not unpack it.",
             "# New, empty stick (FAT32): unpack the ZIP and drag everything in it onto the stick.",
             f"# Every step and help: {REPOSITORY}#run-on-the-sp-16",
             "type=app", f"id={name}", f"name={display}", f"version={version}",
             f"launcher={LAUNCHER_NAME} {launcher_version()}"]
    for path, (body, _) in sorted(files.items()):
        lines.append(f"file {hashlib.sha256(body).hexdigest()} {len(body)} {path}")
        lines += [f"old {sha} {old}" for sha, old in earlier.get(path, [])]
    return "\n".join([*lines, "end", ""])


def boot_folder() -> pathlib.Path:
    folder = ROOT / "boot"
    if not (folder / "build.sh").is_file():
        raise Refused("boot/ is empty: it is a submodule. Run git submodule update --init")
    return folder


def launcher_version() -> int:
    source = (boot_folder() / "src" / "boot.h").read_text(encoding="utf-8")
    version = re.search(r"^#define LAUNCHER_VERSION (\d+)\b", source, re.M)
    if not version or f'#define LAUNCHER "{LAUNCHER_NAME}"' not in source:
        raise Refused("boot/src/boot.h: no LAUNCHER and LAUNCHER_VERSION")
    return int(version[1])


def check_layout(files: dict[str, bytes], app: str, *, launcher: bool = True) -> None:
    """The ZIP holds only what package.txt lists, in the places that the launcher takes it from. Nothing in it can be
    called like a folder with a user's files, apart from Plugins: a Mac replaces that one when the ZIP's files are dragged
    onto a stick in use, so package.txt and every guide say to put the ZIP in updates there."""
    allowed = {PACKAGE_LIST, BOOT_IMAGE, *(f"{APP_FOLDER}/{file}" for file in (app, *APP_FILES))}
    seen = set()
    for path in files:
        parts = path.split("/")
        if (any(part.startswith(".") or part.endswith((" ", ".")) or not part or not part.isprintable() or not part.isascii()
                or any(ch in INVALID_PATH_CHARS for ch in part) for part in parts) or len(path) > 200):
            raise Refused(f"release ZIP: invalid path {path!r}")
        if path.casefold() in seen:
            raise Refused(f"release ZIP: {path} appears twice")
        seen.add(path.casefold())
        if path not in allowed and not (len(parts) == 2 and parts[0] == PLUGIN_FOLDER and path.endswith(".clap")):
            raise Refused(f"release ZIP: {path} does not belong in it")
    for path in sorted(allowed - ({BOOT_IMAGE} if not launcher else set())):
        if path not in files:
            raise Refused(f"release ZIP: {path} is missing")
    lines = files[PACKAGE_LIST].decode("utf-8", "replace").splitlines()
    listed = [re.fullmatch(r"file ([0-9a-f]{64}) ([0-9]{1,10}) (.+)", line) for line in lines if line.startswith("file ")]
    if lines[-1:] != ["end"] or None in listed or \
            sorted((entry[3], entry[1], int(entry[2])) for entry in listed) != \
            sorted((path, hashlib.sha256(body).hexdigest(), len(body)) for path, body in files.items() if path != PACKAGE_LIST):
        raise Refused(f"release ZIP: {PACKAGE_LIST} does not list its files")
    header = dict(line.split("=", 1) for line in lines if re.match("[a-z]+=", line))
    for key, value in {"type": "app", "id": re.escape(app), "name": r"\S.*", "version": r"[0-9]\S*",
                       "launcher": rf"{LAUNCHER_NAME} [0-9]+"}.items():
        if not re.fullmatch(value, header.get(key, "")):
            raise Refused(f"release ZIP: {PACKAGE_LIST} has no usable {key}")


def app_ini(ident: dict) -> str:
    name = ident["NAME"]
    return f"""# What the launcher needs to know about {ident['DISPLAY_NAME']}
name={ident['DISPLAY_NAME']}
exe={name}
data=data
conf={name}.conf
prefix={name.upper()}_
animation=vhs
splash={SPLASH}
units=sp16,djs1000
"""


def launcher_image() -> bytes:
    """boot/autoexec.bin. It is encrypted with the SP-16's key, which no repository has, so it is made by hand
    and checked in there. It must be the one of this state of boot/."""
    boot = boot_folder()
    folder = pathlib.Path(os.environ.get("LAUNCHER_FROM") or boot)
    make = "Make it with boot/encrypt.py (boot/README.md, \"Build autoexec.bin\")"
    if not (folder / BOOT_IMAGE).is_file() or not (folder / BOOT_NOTE).is_file():
        raise Refused(f"the launcher boot/{BOOT_IMAGE} is missing. {make}")
    image = (folder / BOOT_IMAGE).read_bytes()
    note = (folder / BOOT_NOTE).read_text(encoding="utf-8").split()
    if len(note) != 2 or not image or len(image) % BOOT_SECTOR or hashlib.sha256(image).hexdigest() != note[0]:
        raise Refused(f"boot/{BOOT_IMAGE} is not the file that boot/{BOOT_NOTE} describes. {make}")
    state = subprocess.run(["sh", str(boot / "build.sh"), "id"], capture_output=True, text=True, check=True).stdout.strip()
    if note[1] != state:
        raise Refused(f"boot/{BOOT_IMAGE} was made from {note[1]}, and boot/ is now {state}. {make}")
    return image


LV2_NOTICES = {
    "LV2-LICENSE.txt": "third_party/lv2/LICENSE",
    "SERD-LICENSE.txt": "third_party/serd/LICENSE",
}
NOTICES = {
    "LICENSE": "LICENSE",
    "LICENSING.md": "LICENSING.md",
    "THIRD_PARTY.md": "THIRD_PARTY.md",
    "LICENSE-hdslave-plugins.txt": "LICENSE-hdslave-plugins.txt",
    "CLAP-LICENSE.txt": "third_party/clap/LICENSE",
    **LV2_NOTICES,
    "ZLIB-LICENSE.txt": "third_party/zlib/LICENSE",
    "DR-LIBS-LICENSE.txt": "third_party/dr_libs/LICENSE",
    "ABLETON-LINK-LICENSE.txt": "third_party/ableton-link/LICENSE.md",
    "ABLETON-LINK-GPL-2.0.txt": "third_party/ableton-link/GNU-GPL-v2.0.md",
    "ASIO-LICENSE.txt": "third_party/ableton-link/modules/asio-standalone/LICENSE_1_0.txt",
    "MIDI-GUIDE-LICENSE.txt": "resources/midi-guide/LICENSE.txt",
    "MIDI-GUIDE.txt": "resources/midi-guide/NOTICE.txt",
    "FDLIBM-LICENSE.txt": "licenses/FDLIBM-LICENSE.txt",
    "BOOTMENU-LICENSE.txt": "licenses/BOOTMENU-LICENSE.txt",
    "VMPC2000XL-LICENSE.txt": "licenses/VMPC2000XL-LICENSE.txt",
    "DEJAVU-LICENSE.txt": "resources/fonts/DEJAVU-LICENSE.txt",
    "INTER-LICENSE.txt": "resources/fonts/INTER-LICENSE.txt",
    "NUNITO-LICENSE.txt": "resources/fonts/NUNITO-LICENSE.txt",
    "JETBRAINSMONO-LICENSE.txt": "resources/fonts/JETBRAINSMONO-LICENSE.txt",
}
LICENSE_NAME = re.compile(r"(^|/)(licen[sc]e|copying|notice|ofl|third_party|mit(?:-0)?-.*\.txt$)", re.I)


def licenses_text(ident: dict, docs: dict[str, tuple[bytes, int]]) -> str:
    """One file with every license and notice of what is in the ZIP. A text that several parts share is there once."""
    texts = {}
    for name, source in NOTICES.items():
        texts.setdefault((ROOT / source).read_text(encoding="utf-8").strip("\n"), []).append(name)
    for path, (body, _) in sorted(docs.items()):
        if path.startswith(f"{BUNDLED_DOCS}/") and LICENSE_NAME.search(path.split("/", 2)[2]):
            texts.setdefault(body.decode("utf-8-sig").replace("\r\n", "\n").strip("\n"), []).append(
                f"{path.split('/')[1]}: {path.rsplit('/', 1)[1]}")
    line = "=" * 100
    contents = [", ".join(dict.fromkeys(names)) for names in texts.values()]
    return "\n".join([
        f"{ident['DISPLAY_NAME']} {ident['VERSION']}, its launcher and the plug-ins that come with it: licenses and notices", "",
        "Find the source code at", source_url(ident) or REPOSITORY, "", "CONTENTS", "",
        *(textwrap.fill(names, 100, initial_indent=f"{number:>3}  ", subsequent_indent=" " * 5)
          for number, names in enumerate(contents, 1)),
        *(part for (text, _), (number, names) in zip(texts.items(), enumerate(contents, 1))
          for part in ("", "", line, textwrap.fill(f"{number}  {names}", 100), line, "", text)), ""])


def checked_source_url(source: str) -> str:
    if not source:
        return ""
    try:
        url = urlsplit(source)
        valid = (url.scheme in ("http", "https") and url.hostname and url.username is None
                 and (url.port is None or url.port > 0))
    except ValueError:
        valid = False
    if not valid or re.search(r'[^!-~]|[<>"\\]', source):
        raise Refused("DRIFTOS_SOURCE_URL or SOURCE-URL.txt must contain an HTTP or HTTPS source URL")
    return source


def source_url(ident: dict) -> str:
    """Resolve the corresponding source for the browser, installation guide and source archive."""
    custom = os.environ.get("DRIFTOS_SOURCE_URL", "").strip()
    if custom:
        return checked_source_url(custom)
    github_repo = os.environ.get("GITHUB_REPOSITORY", "hdslave/DriftOS")
    if re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", github_repo):
        build_repo = f"https://github.com/{github_repo}"
        version = ident["VERSION"]
        release_tag = f"v{version}"
        revision = os.environ.get("GITHUB_SHA", "")
        if os.environ.get("GITHUB_REF") == f"refs/tags/{release_tag}":
            return f"{build_repo}/releases/download/{release_tag}/{ident['NAME']}-{version}-source.tar.gz"
        if re.fullmatch(r"[0-9a-f]{40}", revision):
            return f"{build_repo}/tree/{revision}"
    release_source = ROOT / "SOURCE-URL.txt"
    if release_source.is_file():
        return checked_source_url(release_source.read_text(encoding="utf-8").strip())
    return ""


def install_text(ident: dict) -> str:
    name, display, version = ident["NAME"], ident["DISPLAY_NAME"], ident["VERSION"]
    file = f"{name}-{version}.zip"
    return f"""{display} {version} for the Pioneer DJ TORAIZ SP-16


UPDATE, OR ADD {display.upper()} TO A STICK IN USE

1. Do not format the stick: your projects are on it. Copy the whole stick to your computer as a backup.
2. Put {file} in the folder updates on the stick, as it is. Do not unpack it. If Safari unpacked it, use that folder.
   No updates folder? The stick has an older start menu. Make a folder named updates and put the ZIP in it. Then unpack
   the ZIP on your computer and copy one file from it, {BOOT_IMAGE}, to the top of the stick, over the old one.
3. Eject the stick, switch the SP-16 on without it, wait for the usual home screen and insert it.

The start menu checks the ZIP, installs it and deletes it from updates. The old version starts until the new one is
complete, also when the stick is pulled out halfway. Your projects, samples, settings and own plug-ins stay as they are.
Never drag the unpacked ZIP onto a stick in use: a Mac would replace the whole Plugins folder.


INSTALL ON A NEW STICK

1. The stick must be empty and FAT32, with one partition. FORMATTING ERASES THE WHOLE STICK, so copy your files off it
   first. A stick of 32 GB or less is easiest.
   Windows: right-click the stick in This PC, choose Format and set File system to FAT32.
   Mac: in Disk Utility choose View > Show All Devices, select the stick's top line, click Erase, set Scheme to
        Master Boot Record (not GUID) and Format to MS-DOS (FAT).
   Linux: format it as FAT in Disks or the file manager.
2. Unpack {file} on your computer.
3. Drag everything inside the unpacked folder onto the stick, not into a folder on it.
4. Eject the stick, switch the SP-16 on without the stick, wait for the usual home screen and insert it.

The first start sorts the files into their folders, which takes a moment. Leave the stick in.


START

The menu opens first. Turn SELECT to {display} and press it, or wait 8 seconds.
From then on the stick can stay in when you switch the SP-16 on. After erasing the whole stick, start once as above
again, with the stick out at first.
To go back to the menu, hold SHIFT + BACK for 2 seconds. BACK twice then starts the SP-16's own software.
To switch off, save your project, hold the rear POWER switch until the unit is off, and only then remove the stick.
Nothing is installed on the SP-16. Without the stick it starts as it always did.


WHAT IS ON THE STICK

{BOOT_IMAGE}          the start menu
apps/                 a folder for each program
data/                 settings and presets. Updates never touch it
Plugins/              plug-ins, for every program
updates/              put new files here
PIONEER DJ SAMPLER/   projects, samples, scenes, renders and MIDI files, saved by the SP-16. Leave it to the SP-16: a Mac
                      deletes what is in it if you copy a folder with this name and choose Replace


PROGRAMS, PLUG-INS AND SAMPLES

Put any of these in updates, and the start menu adds it at the next start:
   another program's ZIP, like EMBER16's. Keep a copy on your computer for the optional MIDI guides.
   The menu installs the program and leaves your MIDI library alone.
   a plug-in's ZIP. You can also copy a .clap file into Plugins yourself
   a folder or a ZIP of your samples. The menu asks first, adds it to Samples and never replaces a sound
A plug-in that you delete stays deleted after an update. {BUNDLED_LIST} lists the ones that come with {display}.


SETTINGS OF THE START MENU (optional)

bootmenu.conf at the top of the stick, one line for each:
default={name}    this program after the countdown, not the last one
timeout=8         the menu's countdown in seconds, 0 for none
show_official=0   leaves the SP-16's own software out of the menu


IF IT DOES NOT START

The usual home screen comes up with the stick in: pull the stick, wait three seconds and insert it again.
The SP-16's own software stays on the screen: check that the stick is FAT32 and that {BOOT_IMAGE} is not in a folder.
It stays only at some starts: the stick may have a second, hidden partition, as a Mac makes it with GUID Partition Map.
{REPOSITORY}#check-that-the-stick-has-one-partition says how to look and what to do.
The ZIP is still in updates: the menu says why. Download it again, or free some space.
Something is wrong with an update: data/bootmenu/replaced has the version before.
Still stuck? Report it at {REPOSITORY}/issues with the file data/bootmenu/log.txt from your stick.


SOURCE CODE

{source_url(ident) or REPOSITORY}
"""


def write_zip(path: pathlib.Path, files: dict[str, tuple[bytes, int]]) -> None:
    when = stamp()
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for name, (body, mode) in sorted(files.items()):
            info = zipfile.ZipInfo(name, when)
            info.create_system = 3
            info.external_attr = (0o100000 | mode) << 16
            info.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(info, body, compresslevel=9)


def chord_bank() -> bytes:
    bank = pathlib.Path(os.environ.get("MIDI_CHORD_SETS") or ROOT / "resources/chords/Reverie.tsv")
    limit = 1024 * 1024
    with bank.open("rb") as source:
        data = source.read(limit + 1)
    try:
        header = data.decode("utf-8-sig").splitlines()[:1]
    except UnicodeDecodeError:
        header = []
    if len(data) > limit or header != ["DriftOS Chords 1"]:
        raise Refused(f"{bank.name}: MIDI_CHORD_SETS must be a UTF-8 DriftOS Chords 1 bank of at most 1 MiB")
    return data


def build(app_path: pathlib.Path, directory: pathlib.Path, ident: dict, *, launcher: bool = True) -> None:
    app = app_path.read_bytes()
    check_arm(app, str(app_path), (2, 3))
    check_app_info(app_path, ident)
    image = launcher_image() if launcher else None
    name = ident["NAME"]
    pins = read_pins(pathlib.Path(os.environ.get("PINS") or ROOT / "tools" / "bundled-plugins.tsv"))
    bundled = {}
    plugin_table = add_plugins(bundled, pins)
    retired = check_retired(ROOT / "tools" / "retired-plugins.tsv", bundled)
    plugins = single_files({path: entry for path, entry in bundled.items() if path.startswith("Plugins/")}, pins)
    earlier = earlier_plugins(pins, plugins, retired, read_table(ROOT / "tools" / "shipped-plugins.tsv", SHIPPED_COLUMNS),
                              complete=not os.environ.get("PINS"))

    docs = {path: entry for path, entry in bundled.items() if not path.startswith("Plugins/")}
    licenses = licenses_text(ident, docs).encode()
    texts = {"INSTALL.txt": install_text(ident).encode(), BUNDLED_LIST: plugin_table.encode(), LICENSES: licenses,
             f"{ident['DISPLAY_NAME']} User Manual.pdf": (ROOT / "docs/manual/DriftOS User Manual.pdf").read_bytes(),
             "audio-check/core3-ab.md": (ROOT / "docs/core3-ab.md").read_bytes(),
             "audio-check/bench_sp16_codec.py": (ROOT / "tests/bench/bench_sp16_codec.py").read_bytes(),
             **{f"audio-check/core3-ab/{profile.name}": profile.read_bytes()
                for profile in sorted((ROOT / "docs/core3-ab").glob("*.conf"))}}
    docs |= {path: (body, 0o644) for path, body in texts.items()}

    files = {f"{APP_FOLDER}/{name}": (app, 0o755), **plugins}
    for path, body in {"app.ini": app_ini(ident).encode(), LICENSES: licenses, "Chords/MIDI.tsv": chord_bank(),
                       "MIDI/presets.tsv": (ROOT / "resources/midi-guide/presets.tsv").read_bytes(),
                       SPLASH: (ROOT / "resources/boot" / SPLASH).read_bytes()}.items():
        files[f"{APP_FOLDER}/{path}"] = (body, 0o644)
    if image:
        files[BOOT_IMAGE] = (image, 0o644)
    files[PACKAGE_LIST] = (package_list(ident, files, earlier).encode(), 0o644)
    check_layout({path: body for path, (body, _) in files.items()}, name, launcher=launcher)

    stem = f"{name}-{ident['VERSION']}"
    zip_name = f"{stem}.zip" if launcher else f"{stem}-without-launcher.zip"
    docs_name = f"{stem}-docs.zip"
    checksum_name = f"{stem}.sha256"
    notices_name = f"{stem}-lv2-notices.txt"
    directory.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=directory) as staging:
        staged = pathlib.Path(staging)
        executable = staged / name
        executable.write_bytes(app)
        executable.chmod(0o755)
        write_zip(staged / zip_name, files)
        write_zip(staged / docs_name, docs)
        # Keep the two ISC notices available alongside the standalone executable.
        notices = b"\n\n".join((ROOT / source).read_bytes().rstrip(b"\n") for source in LV2_NOTICES.values())
        (staged / notices_name).write_bytes(notices + b"\n")
        outputs = (name, zip_name, docs_name, notices_name)
        sums = [f"{hashlib.sha256((staged / item).read_bytes()).hexdigest()}  {item}\n" for item in outputs]
        (staged / checksum_name).write_text("".join(sums), encoding="utf-8")
        for item in (*outputs, checksum_name):
            (staged / item).replace(directory / item)
    print(f"{directory / zip_name}: {len(files)} files")
    print(f"{directory / docs_name}: {len(docs)} files")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("program", nargs="?", type=pathlib.Path, help="unit build of the app")
    parser.add_argument("--identity", action="store_true", help="print the app's executable name and version")
    parser.add_argument("--source-url", action="store_true", help="print the corresponding source URL when available")
    parser.add_argument("--check-zip", type=pathlib.Path, metavar="ZIP",
                        help="check a finished release ZIP: every file is in its place and in package.txt")
    parser.add_argument("--check-launcher", action="store_true",
                        help="check that boot/autoexec.bin is there and belongs to this state of boot/")
    parser.add_argument("--without-launcher", action="store_true",
                        help="leave autoexec.bin out, for a build that nobody installs (no release)")
    args = parser.parse_args()
    try:
        ident = identity()
        if args.check_zip:
            with zipfile.ZipFile(args.check_zip) as archive:
                members = [info.orig_filename for info in archive.infolist()]
                if len({path.casefold() for path in members}) != len(members):
                    raise Refused("release ZIP: a file appears twice")
                check_layout({path: archive.read(path) for path in members}, ident["NAME"])
            print(f"{args.check_zip}: complete, and every file is in its place")
            return 0
        if args.check_launcher:
            print(f"{BOOT_IMAGE}: {len(launcher_image())} bytes, made from this state of boot/")
            return 0
        if args.identity:
            print(ident["NAME"], ident["VERSION"])
            return 0
        if args.source_url:
            print(source_url(ident))
            return 0
        program = args.program or ROOT / "deliverables" / "unit-armel" / ident["NAME"]
        directory = pathlib.Path(os.environ.get("PACKAGE_DIR") or ROOT / "deliverables" / "package")
        build(program, directory, ident, launcher=not args.without_launcher)
    except (Refused, OSError, zipfile.BadZipFile) as error:
        print(f"stick-package: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
