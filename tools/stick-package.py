#!/usr/bin/env python3
"""Create the SP-16 stick ZIP from the app, the launcher in boot/ and pinned CLAP releases."""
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
import zlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
EF_ARM_EABI_VER5 = 0x05000000
EF_ARM_ABI_FLOAT_HARD = 0x400
PIN_COLUMNS = ("plugin", "version", "repository", "tag", "asset", "zip_sha256", "clap_sha256")
BOOT_IMAGE = "autoexec.bin"
BOOT_NOTE = "autoexec.txt"  # beside it in boot/: its SHA-256 and which state of boot/ it was made from (boot/encrypt.py)
BOOT_SECTOR = 512
PLUGIN_DOCS = "PluginDocs"
PLUGIN_DOC_FILES = {"INSTALL.txt", "README.md", "THIRD_PARTY.md"}
# The ZIP's one folder is the program's own, <name>-app. The launcher moves it to apps/<name> (boot/src/place.c). Finder's
# Replace deletes a folder of the same name with everything in it, so the ZIP must never bring one that a user can have
# files in: apps, Projects, Samples, Presets, Plugins, driftos-data and any other. check_layout() refuses them.
NEW_PROGRAM = "-app"
PACKAGE_LIST = "package.txt"
# DriftOS moves the plug-ins from here to the stick's Plugins/ when it starts (src/app/BundledPlugins.h).
NEW_PLUGINS = "plug-ins-to-install"
PLUGIN_LIST = "list.tsv"
PACKAGE_FOLDERS = (NEW_PLUGINS, "MIDI", "Chords", "docs")
PACKAGE_FILES = ("app.ini", "INSTALL.txt", PACKAGE_LIST)
BUNDLED_DOCS = "docs/plug-ins"  # one folder per plug-in: its manual and licenses
RETIRED_COLUMNS = ("old file", "replacement", "release", "sha256")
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
    if suffix not in ("", "-alpha", "-experimental"):
        raise Refused("SP16_RELEASE_SUFFIX must be empty, -alpha or -experimental")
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
    """Whether a release ZIP holds what the user drags into Plugins/: <File>.clap and at most one folder (sp16plugins
    SPEC 2.5). Releases made before that rule unzip at the root of the stick, under Plugins/ and PluginDocs/."""
    return not {info.orig_filename.split("/")[0] for info in archive.infolist()} & {"Plugins", PLUGIN_DOCS}


def check_plugin_path(info: zipfile.ZipInfo, used: dict[str, tuple[str, bool]], name: str,
                      dragged: bool = False) -> list[str]:
    """The member's place under Plugins/ or PluginDocs/. In the dragged form <Folder>/docs/ becomes
    PluginDocs/<Folder>-docs/."""
    path = info.orig_filename
    directory = info.is_dir()
    parts = (path[:-1] if directory else path).split("/")
    if dragged:
        if len(parts) > (1 if directory else 2) and parts[1] == "docs":
            parts = [PLUGIN_DOCS, f"{parts[0]}-docs", *parts[2:]]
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
    """Where a plug-in's document goes in the program's folder: docs/plug-ins/<plug-in>/, None for one that is left out. An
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
                parts = check_plugin_path(info, used, name, dragged)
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
    head = [f"The plug-ins that come with DriftOS. It puts them in Plugins on the stick. Manuals: {BUNDLED_DOCS}/",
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


def plugins_to_install(files: dict[str, tuple[bytes, int]], pins: list[dict[str, str]], retired: list[list[str]],
                       shipped: list[list[str]], *, complete: bool = True) -> dict[str, tuple[bytes, int]]:
    """The bundled plug-ins as DriftOS installs them: one file each, and the list that tells an earlier ZIP's copy from a
    file of the user's. `complete` refuses a pin that `shipped` lacks: a later update could not replace that version."""
    out = {}
    lines = ["# DriftOS moves these plug-ins to Plugins/ when it starts."]
    claps = {hashlib.sha256(body).hexdigest(): path for path, (body, _) in files.items()
             if path.startswith("Plugins/") and path.translate(ASCII_LOWER).endswith(".clap")}
    others = [path for path in files if path.startswith("Plugins/") and path not in claps.values()]
    if others:
        raise Refused(f"{others[0]}: a bundled plug-in must be one .clap file, so that DriftOS can install it with one move")
    for pin in pins:
        path = claps[pin["clap_sha256"]]
        file = path.rsplit("/", 1)[1]
        if file in out:
            raise Refused(f"{pin['plugin']}: {file} is bundled twice")
        out[file] = files[path]
        lines.append(f"plug-in\t{file}\t{pin['clap_sha256']}")
        names = {file}
        for old, replacement, *_ in retired:
            pair = {name.removeprefix("Plugins/") for name in (old, replacement)}
            if old.startswith("Plugins/") and file in pair:
                names |= pair
        lines += [f"name\t{name}" for name in sorted(names - {file})]
        versions = [sha for plugin, _, sha in shipped if plugin == pin["plugin"]]
        if complete and pin["clap_sha256"] not in versions:
            raise Refused(f"{pin['plugin']} {pin['version']}: add its line to tools/shipped-plugins.tsv, so that a later "
                          "update can replace it on a stick")
        lines += [f"shipped\t{sha}" for sha in versions]
    out[PLUGIN_LIST] = ("\n".join([*lines, "end", ""]).encode(), 0o644)
    return {f"{NEW_PLUGINS}/{file}": entry for file, entry in out.items()}


def check_layout(names: list[str], app: str, *, launcher: bool = True) -> None:
    """Dragging the ZIP's contents onto a stick must be safe even where the computer replaces whole folders: beside the
    launcher there is only the program's folder, with nothing in it but what DriftOS brings."""
    folder = app + NEW_PROGRAM
    seen = set()
    for path in names:
        parts = path.removesuffix("/").split("/")
        if (any(part in ("", ".", "..") or part.startswith(".") or part.endswith((" ", ".")) or not part.isprintable()
                or any(ch in INVALID_PATH_CHARS for ch in part) for part in parts) or len(path) >= 200):
            raise Refused(f"stick ZIP: invalid path {path!r}")
        if path.casefold() in seen:
            raise Refused(f"stick ZIP: {path} appears twice")
        seen.add(path.casefold())
        if path == BOOT_IMAGE:
            continue
        if parts[0] != folder:
            raise Refused(f"stick ZIP: {path} is outside {folder}/. Replacing {parts[0]} on a stick could delete a user's "
                          "files")
        if len(parts) == 1 and path.endswith("/") or path in {f"{folder}/{file}" for file in (app, *PACKAGE_FILES)}:
            continue
        if len(parts) < 2 or parts[1] not in PACKAGE_FOLDERS or (len(parts) == 2 and not path.endswith("/")):
            raise Refused(f"stick ZIP: unexpected {path}. {folder}/ holds only {app}, "
                          f"{', '.join((*PACKAGE_FILES, *PACKAGE_FOLDERS))}")
        if parts[1] == NEW_PLUGINS and len(parts) > 2 and (
                len(parts) != 3 or path.endswith("/") or parts[2] != PLUGIN_LIST and not parts[2].endswith(".clap")):
            raise Refused(f"stick ZIP: unexpected {path}. {NEW_PLUGINS}/ holds only plug-in files and {PLUGIN_LIST}")
    needed = [f"{folder}/{file}" for file in (app, *PACKAGE_FILES, f"{NEW_PLUGINS}/{PLUGIN_LIST}")]
    for path in [BOOT_IMAGE, *needed] if launcher else needed:
        if path.casefold() not in seen:
            raise Refused(f"stick ZIP: {path} is missing")


def package_list(files: dict[str, tuple[bytes, int]]) -> str:
    """What the launcher compares the folder on the stick with before it moves it, and what it deletes from the version
    before. A `work` line names a file that DriftOS uses up itself."""
    return "".join(f"{'work' if path.startswith(NEW_PLUGINS + '/') else 'file'}\t{zlib.crc32(body):08x}\t{len(body)}\t{path}\n"
                   for path, (body, _) in sorted(files.items())) + "end\n"


def app_ini(ident: dict) -> str:
    name = ident["NAME"]
    return f"""# What the launcher needs to know about {ident['DISPLAY_NAME']}
name={ident['DISPLAY_NAME']}
exe={name}
data={name}-data
conf={name}.conf
prefix={name.upper()}_
animation=vhs
"""


def launcher_image() -> bytes:
    """boot/autoexec.bin. It is encrypted with the SP-16's key, which this repository doesn't have, so it is made by hand
    and checked in. It must be the one of this state of boot/."""
    folder = pathlib.Path(os.environ.get("LAUNCHER_FROM") or ROOT / "boot")
    make = "Make it with boot/encrypt.py (boot/README.md, \"Build autoexec.bin\")"
    if not (folder / BOOT_IMAGE).is_file() or not (folder / BOOT_NOTE).is_file():
        raise Refused(f"the launcher boot/{BOOT_IMAGE} is missing. {make}")
    image = (folder / BOOT_IMAGE).read_bytes()
    note = (folder / BOOT_NOTE).read_text(encoding="utf-8").split()
    if len(note) != 2 or not image or len(image) % BOOT_SECTOR or hashlib.sha256(image).hexdigest() != note[0]:
        raise Refused(f"boot/{BOOT_IMAGE} is not the file that boot/{BOOT_NOTE} describes. {make}")
    state = subprocess.run(["sh", str(ROOT / "boot" / "build.sh"), "id"], capture_output=True, text=True, check=True).stdout.strip()
    if note[1] != state:
        raise Refused(f"boot/{BOOT_IMAGE} was made from {note[1]}, and boot/ is now {state}. {make}")
    return image


def bootmenu_text(ident: dict) -> str:
    name, display = ident["NAME"], ident["DISPLAY_NAME"]
    return f"""THE LAUNCHER

{BOOT_IMAGE} at the top of the stick is the launcher. The SP-16 starts it when you insert the stick on its home screen.
One program on the stick starts at once. With more there is a menu. Hold MODE while the stick starts to always see it.

Turn SELECT or press up and down to move, press SELECT to start. HOME looks for programs again. BACK twice starts the
SP-16's own software. In a program that has no way back to the menu, switch the unit off and on.

What it puts away for you at the next start:
{name}-app, or another program's <name>-app     goes to apps/<name>
A plug-in's .clap and its folder           go to Plugins
A plug-in that has the same file name as one in Plugins takes its place. The one before is kept in Plugins/.replaced.


FILES IT WRITES

bootmenu.log    what happened. Send it with a report
bootmenu.last   the program that ran last, where the menu starts


SETTINGS (optional)

bootmenu.conf at the top of the stick, one line for each:
default={name}    this program after the countdown, not the last one
timeout=8         the menu's countdown in seconds, 0 for none
show_official=0   leaves the SP-16's own software out of the menu


The launcher comes from EMBER16's boot launcher (https://github.com/spember16/ember16, AGPL-3.0) and the freesp16 boot
menu (https://github.com/freesp16/bootmenu, GPL-3.0-or-later, licenses/BOOTMENU-LICENSE.txt), with {display}'s changes
(AGPL-3.0, LICENSE). Its source code is the folder boot in {display}'s.
"""


LV2_NOTICES = {
    "licenses/LV2-LICENSE.txt": "third_party/lv2/LICENSE",
    "licenses/SERD-LICENSE.txt": "third_party/serd/LICENSE",
}
NOTICES = {
    "LICENSE": "LICENSE",
    "LICENSING.md": "LICENSING.md",
    "THIRD_PARTY.md": "THIRD_PARTY.md",
    "LICENSE-hdslave-plugins.txt": "LICENSE-hdslave-plugins.txt",
    "licenses/CLAP-LICENSE.txt": "third_party/clap/LICENSE",
    **LV2_NOTICES,
    "licenses/ZLIB-LICENSE.txt": "third_party/zlib/LICENSE",
    "licenses/DR-LIBS-LICENSE.txt": "third_party/dr_libs/LICENSE",
    "licenses/ABLETON-LINK-LICENSE.txt": "third_party/ableton-link/LICENSE.md",
    "licenses/ABLETON-LINK-GPL-2.0.txt": "third_party/ableton-link/GNU-GPL-v2.0.md",
    "licenses/ASIO-LICENSE.txt": "third_party/ableton-link/modules/asio-standalone/LICENSE_1_0.txt",
    "licenses/MIDI-GUIDE-LICENSE.txt": "resources/midi-guide/LICENSE.txt",
    "MIDI-GUIDE.txt": "resources/midi-guide/NOTICE.txt",
    "licenses/FDLIBM-LICENSE.txt": "licenses/FDLIBM-LICENSE.txt",
    "licenses/BOOTMENU-LICENSE.txt": "licenses/BOOTMENU-LICENSE.txt",
    "licenses/VMPC2000XL-LICENSE.txt": "licenses/VMPC2000XL-LICENSE.txt",
    "licenses/DEJAVU-LICENSE.txt": "resources/fonts/DEJAVU-LICENSE.txt",
    "licenses/INTER-LICENSE.txt": "resources/fonts/INTER-LICENSE.txt",
    "licenses/JETBRAINSMONO-LICENSE.txt": "resources/fonts/JETBRAINSMONO-LICENSE.txt",
}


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


def install_text(ident: dict, pins: list[dict[str, str]]) -> str:
    name, display, version = ident["NAME"], ident["DISPLAY_NAME"], ident["VERSION"]
    plugins = textwrap.fill(f"{display} comes with {', '.join(pin['plugin'] for pin in pins)}.", 118)
    repo = "https://github.com/hdslave/DriftOS"
    source = source_url(ident) or repo
    folder = name + NEW_PROGRAM
    return f"""{display} {version} for the Pioneer DJ TORAIZ SP-16


INSTALL ON A NEW STICK

1. The stick must be FAT32. If it already is, go to step 2. FORMATTING ERASES THE WHOLE STICK, so copy your files off
   it first. A stick of 32 GB or less is easiest.
   Windows: right-click the stick in This PC, choose Format and set File system to FAT32.
   Mac: in Disk Utility choose View > Show All Devices, select the stick, click Erase, set Scheme to Master Boot Record
        and Format to MS-DOS (FAT).
   Linux: format it as FAT in Disks or the file manager.
2. Extract the ZIP on your computer.
3. Drag everything inside the extracted folder onto the stick, not into a folder on it. That is two items:
   {BOOT_IMAGE}   {folder}
4. Eject the stick.


START

1. Turn your speakers down. Switch the SP-16 on without the stick and wait for its usual home screen.
2. Insert the stick. The first start after an install or update takes a little longer: {folder} moves to
   apps/{name}, where every program has its folder. Leave the stick in.
3. {display} starts. If the stick has other programs too, a menu opens: turn SELECT to {display} and press it.

To switch off, save your project, hold the rear POWER switch until the unit is off, and only then remove the stick.
To go to the menu, hold SHIFT + BACK for 2 seconds. BACK twice then starts the stock software.
Nothing is installed on the SP-16. Without the stick it starts as it always did.


UPDATE

1. Do not format the stick: your projects are on it. Copy the whole stick to your computer as a backup.
2. Extract the new ZIP on your computer and look for the folder {folder} in it.
   NOT THERE? STOP. That ZIP is version 0.0.7 or older. On a Mac, dragging it onto your stick can delete your settings,
   older projects and plug-ins.
3. Drag {BOOT_IMAGE} and {folder} onto the stick and choose Replace. Do not choose Keep Both.
4. Eject the stick. If the copy was interrupted, copy both again. The version before stays until the new one is complete.

This is safe on a Mac too, because neither holds anything of yours. Your files are in these folders, which the ZIP does
not contain:
   Projects   Samples   Presets   Plugins   {name}-data (settings, recovery copies and older projects: never delete it)
If you used another boot menu, {BOOT_IMAGE} replaces it.


PLUG-INS

{plugins}
It puts them in Plugins when it starts. An update replaces a plug-in only when the file is an unchanged earlier version.
Any other plug-in stays as it is: to get the one from the ZIP instead, delete yours and copy the ZIP again. A plug-in
from this list that you delete comes back with the next update. The manuals are in {BUNDLED_DOCS} beside this file.
docs/PLUGINS.txt lists versions, file names and licenses.

To add a plug-in, extract its ZIP on your computer and drag what is inside onto the stick: the .clap file, and the
folder beside it if there is one. The launcher puts them in Plugins at the next start. You can also drop them in Plugins
yourself. If the ZIP has a Plugins folder, open that and drag what is inside. Never drag a Plugins folder itself onto the
stick: a Mac would replace all your plug-ins.


OTHER PROGRAMS

Every program has a folder in apps, and the menu shows them all. To add one, drag its own folder into apps.
EMBER16's ZIP holds an apps folder. Open it and drag the folder sp16app inside into apps on the stick. Do not drag its
apps folder: a Mac would replace yours, {display} included. Leave its {BOOT_IMAGE} out too: the one you have starts both.


TIDY AN OLD STICK (optional)

{display} keeps the last versions that an update replaced in {name}-data/{name}/System/replaced-plugins. You can delete
that folder. On a stick from 0.0.7 or older you can also delete two folders on your computer:
   {name}-data/{name}-docs   the old manuals. Keep everything else in {name}-data
   {PLUGIN_DOCS:<{len(name) * 2 + 10}}   the old plug-in manuals, if you added none yourself


IF IT DOES NOT START

The stock software stays on the screen: check that the stick is FAT32 and that {BOOT_IMAGE} is not inside a folder.
The menu has no {display}: copy both items from this ZIP again. Another program's {BOOT_IMAGE} may not know {folder}.
{display} says that plug-ins are missing: copy both items again.
Still stuck? Report it at {repo}/issues with the file bootmenu.log from your stick.

The manual is at {repo}#readme


Find the source code at
{source}
"""


def build(app_path: pathlib.Path, directory: pathlib.Path, ident: dict, *, launcher: bool = True) -> None:
    app = app_path.read_bytes()
    check_arm(app, str(app_path), (2, 3))
    check_app_info(app_path, ident)
    image = launcher_image() if launcher else None
    name = ident["NAME"]
    docs = "docs"
    pins = read_pins(pathlib.Path(os.environ.get("PINS") or ROOT / "tools" / "bundled-plugins.tsv"))
    files = {name: (app, 0o755), "app.ini": (app_ini(ident).encode(), 0o644),
             "INSTALL.txt": (install_text(ident, pins).encode(), 0o644),
             f"{docs}/BOOTMENU.txt": (bootmenu_text(ident).encode(), 0o644)}
    for path, source in NOTICES.items():
        files[f"{docs}/{path}"] = ((ROOT / source).read_bytes(), 0o644)

    checks = f"{docs}/audio-check"
    files[f"{checks}/core3-ab.md"] = ((ROOT / "docs/core3-ab.md").read_bytes(), 0o644)
    files[f"{checks}/bench_sp16_codec.py"] = ((ROOT / "tests/bench/bench_sp16_codec.py").read_bytes(), 0o644)
    for profile in sorted((ROOT / "docs/core3-ab").glob("*.conf")):
        files[f"{checks}/core3-ab/{profile.name}"] = (profile.read_bytes(), 0o644)

    files["MIDI/presets.tsv"] = ((ROOT / "resources/midi-guide/presets.tsv").read_bytes(), 0o644)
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
    files["Chords/MIDI.tsv"] = (data, 0o644)
    plugins = {}
    files[f"{docs}/PLUGINS.txt"] = (add_plugins(plugins, pins).encode(), 0o644)
    retired = check_retired(ROOT / "tools" / "retired-plugins.tsv", plugins)
    waiting = plugins_to_install(plugins, pins, retired, read_table(ROOT / "tools" / "shipped-plugins.tsv", SHIPPED_COLUMNS),
                                 complete=not os.environ.get("PINS"))
    files.update((path, entry) for path, entry in {**plugins, **waiting}.items() if not path.startswith("Plugins/"))
    files[PACKAGE_LIST] = (package_list(files).encode(), 0o644)
    stick = {f"{name}{NEW_PROGRAM}/{path}": entry for path, entry in files.items()}
    if image:
        stick[BOOT_IMAGE] = (image, 0o644)
    check_layout(sorted(stick), name, launcher=launcher)

    when = stamp()
    stem = f"{name}-{ident['VERSION']}"
    zip_name = f"{stem}-stick.zip" if launcher else f"{stem}-stick-without-launcher.zip"
    checksum_name = f"{stem}.sha256"
    notices_name = f"{stem}-lv2-notices.txt"
    directory.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=directory) as staging:
        staged = pathlib.Path(staging)
        executable = staged / name
        executable.write_bytes(app)
        executable.chmod(0o755)
        with zipfile.ZipFile(staged / zip_name, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for path, (body, mode) in sorted(stick.items()):
                info = zipfile.ZipInfo(path, when)
                info.create_system = 3
                info.external_attr = (0o100000 | mode) << 16
                info.compress_type = zipfile.ZIP_DEFLATED
                z.writestr(info, body, compresslevel=9)
        # Keep the two ISC notices available alongside the standalone executable.
        notices = b"\n\n".join(files[f"{docs}/{path}"][0].rstrip(b"\n") for path in LV2_NOTICES)
        (staged / notices_name).write_bytes(notices + b"\n")
        outputs = (name, zip_name, notices_name)
        sums = [f"{hashlib.sha256((staged / item).read_bytes()).hexdigest()}  {item}\n" for item in outputs]
        (staged / checksum_name).write_text("".join(sums), encoding="utf-8")
        for item in (*outputs, checksum_name):
            (staged / item).replace(directory / item)
    print(f"{directory / zip_name}: {len(stick)} files")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("program", nargs="?", type=pathlib.Path, help="unit build of the app")
    parser.add_argument("--identity", action="store_true", help="print the app's executable name and version")
    parser.add_argument("--source-url", action="store_true", help="print the corresponding source URL when available")
    parser.add_argument("--check-zip", type=pathlib.Path, metavar="ZIP",
                        help="check that copying a stick ZIP onto a stick cannot replace a folder with a user's files")
    parser.add_argument("--check-launcher", action="store_true",
                        help="check that boot/autoexec.bin is there and belongs to this state of boot/")
    parser.add_argument("--without-launcher", action="store_true",
                        help="leave autoexec.bin out, for a build that nobody installs (no release)")
    args = parser.parse_args()
    try:
        ident = identity()
        if args.check_zip:
            with zipfile.ZipFile(args.check_zip) as archive:
                check_layout([info.orig_filename for info in archive.infolist()], ident["NAME"])
            print(f"{args.check_zip}: safe to copy onto a stick")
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
