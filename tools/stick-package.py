#!/usr/bin/env python3
"""Create the SP-16 stick ZIP from the app, the pinned VHS boot menu and pinned CLAP releases."""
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
BOOTMENU_COLUMNS = ("version", "repository", "tag", "asset", "zip_sha256", "autoexec_sha256", "source_asset",
                    "source_sha256", "app_name", "app_id")
BOOT_IMAGE = "autoexec.bin"
BOOT_SECTOR = 512
PLUGIN_DOCS = "PluginDocs"
PLUGIN_DOC_FILES = {"INSTALL.txt", "README.md", "THIRD_PARTY.md"}
# The one folder of the ZIP (src/base/PackageFolder.h). Finder's Replace deletes the old folder with everything in it,
# so a folder of the ZIP must never be one a user can have files in: Projects, Samples, Presets, Plugins, PluginDocs,
# driftos-data and any other. check_layout() refuses them.
PACKAGE_FOLDER = "driftos-system"
PACKAGE_NOTE = "DO-NOT-PUT-YOUR-FILES-HERE.txt"
# DriftOS moves the plug-ins from here to the stick's Plugins/ when it starts (src/app/BundledPlugins.h).
NEW_PLUGINS = "plug-ins-to-install"
PLUGIN_LIST = "list.tsv"
PACKAGE_CONTENTS = (NEW_PLUGINS, "MIDI", "Chords", "docs")
BUNDLED_DOCS = "docs/plug-ins"  # in PACKAGE_FOLDER, one folder per plug-in: its manual and licenses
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
    identity and version and carry the first-frame flag: without it the bundled boot menu shows its plain splash."""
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
        raise Refused(f"{app}: no first-frame receipt in its app-info note, so the bundled boot menu "
                      "would skip the VHS transition (tools/launch-transition/README.md)")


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
    """Where a plug-in's document goes in PACKAGE_FOLDER: docs/plug-ins/<plug-in>/, None for one that is left out. An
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
    head = [f"The plug-ins that come with DriftOS. It puts them in Plugins on the stick. Manuals: {PACKAGE_FOLDER}/{BUNDLED_DOCS}/",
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
    lines = [f"# {PACKAGE_FOLDER} is DriftOS's. It moves these plug-ins to Plugins/ when it starts."]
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


def check_layout(names: list[str], app: str) -> None:
    """Dragging the ZIP's contents onto a stick must be safe even where the computer replaces whole folders: beside the
    app and the boot menu there is only PACKAGE_FOLDER, with nothing in it but what DriftOS brings."""
    seen = set()
    for path in names:
        parts = path.removesuffix("/").split("/")
        if (any(part in ("", ".", "..") or part.endswith((" ", ".")) or not part.isprintable()
                or any(ch in INVALID_PATH_CHARS for ch in part) for part in parts)):
            raise Refused(f"stick ZIP: invalid path {path!r}")
        if path.casefold() in seen:
            raise Refused(f"stick ZIP: {path} appears twice")
        seen.add(path.casefold())
        if path in (app, BOOT_IMAGE):
            continue
        if parts[0] != PACKAGE_FOLDER:
            raise Refused(f"stick ZIP: {path} is outside {PACKAGE_FOLDER}/. Replacing {parts[0]} on a stick could delete "
                          "a user's files")
        if len(parts) == 1 and path.endswith("/") or path == f"{PACKAGE_FOLDER}/{PACKAGE_NOTE}":
            continue
        if len(parts) < 2 or parts[1] not in PACKAGE_CONTENTS or (len(parts) == 2 and not path.endswith("/")):
            raise Refused(f"stick ZIP: unexpected {path}. {PACKAGE_FOLDER}/ holds only {', '.join(PACKAGE_CONTENTS)}")
        if parts[1] == NEW_PLUGINS and len(parts) > 2 and (
                len(parts) != 3 or path.endswith("/") or parts[2] != PLUGIN_LIST and not parts[2].endswith(".clap")):
            raise Refused(f"stick ZIP: unexpected {path}. {NEW_PLUGINS}/ holds only plug-in files and {PLUGIN_LIST}")
    for path in (app, BOOT_IMAGE, f"{PACKAGE_FOLDER}/{PACKAGE_NOTE}", f"{PACKAGE_FOLDER}/docs/INSTALL.txt",
                 f"{PACKAGE_FOLDER}/{NEW_PLUGINS}/{PLUGIN_LIST}"):
        if path.casefold() not in seen:
            raise Refused(f"stick ZIP: {path} is missing")


def note_text(display: str, name: str) -> str:
    return f"""Do not put your own files in this folder. The next update of {display} can delete them.

{PACKAGE_FOLDER} holds only what comes with {display}. Your files belong beside it, where no update touches them:

Projects/       your projects
Samples/        your samples and recordings
Presets/        your presets
Plugins/        plug-ins, with the ones you add. {display} puts its own there too, from {NEW_PLUGINS}/
{name}-data/   your settings, recovery copies and older projects. Never delete it

How to install, update and start {display}: docs/INSTALL.txt
"""


def read_bootmenu_pin(path: pathlib.Path) -> dict[str, str]:
    rows = [line.split("\t") for line in path.read_text(encoding="utf-8").splitlines()
            if line.strip() and not line.lstrip().startswith("#")]
    if len(rows) != 1 or len(rows[0]) != len(BOOTMENU_COLUMNS) or not all(rows[0]):
        raise Refused(f"{path}: expected one line of {', '.join(BOOTMENU_COLUMNS)}")
    pin = dict(zip(BOOTMENU_COLUMNS, rows[0]))
    if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", pin["repository"]):
        raise Refused(f"{path}: invalid GitHub repository")
    if not all(re.fullmatch(r"[A-Za-z0-9_.-]+", pin[key]) for key in ("version", "tag", "asset", "source_asset")):
        raise Refused(f"{path}: invalid version, release tag or asset")
    if pin["asset"].translate(ASCII_LOWER) == pin["source_asset"].translate(ASCII_LOWER):
        raise Refused(f"{path}: the boot menu and its source need different asset names")
    if any(not re.fullmatch(r"[0-9a-f]{64}", pin[key]) for key in ("zip_sha256", "autoexec_sha256", "source_sha256")):
        raise Refused(f"{path}: invalid SHA-256")
    pin["plugin"] = "boot menu"
    return pin


def add_bootmenu(files: dict[str, tuple[bytes, int]], docs: str, ident: dict) -> dict[str, bytes]:
    """Put the pinned VHS boot menu at the stick root as autoexec.bin, with a note naming its source.
    Returns the boot menu's own release files: the standalone ZIP and the corresponding source archive."""
    pin = read_bootmenu_pin(pathlib.Path(os.environ.get("BOOTMENU_PIN") or ROOT / "tools" / "bundled-bootmenu.tsv"))
    # The menu plays the transition for the app name and ID compiled into it (tools/launch-transition/README.md).
    if (pin["app_name"], pin["app_id"]) != (ident["DISPLAY_NAME"], ident["APP_ID"]):
        raise Refused(f"boot menu {pin['version']} plays the VHS transition for {pin['app_name']} "
                      f"({pin['app_id']}), not for {ident['DISPLAY_NAME']} ({ident['APP_ID']})")
    local = pathlib.Path(os.environ["BOOTMENU_FROM"]) if os.environ.get("BOOTMENU_FROM") else None
    cache = ROOT / "build" / "bootmenu"
    release = fetch_release(pin, local, cache, local_from="BOOTMENU_FROM")
    source = fetch_release(pin, local, cache, asset="source_asset", digest="source_sha256",
                           what="source archive", local_from="BOOTMENU_FROM")
    with zipfile.ZipFile(io.BytesIO(release)) as archive:
        images = [info for info in archive.infolist() if info.orig_filename.translate(ASCII_LOWER) == BOOT_IMAGE]
        if len(images) != 1 or images[0].orig_filename != BOOT_IMAGE:
            raise Refused(f"boot menu: expected one {BOOT_IMAGE} at the root of {pin['asset']}")
        image = archive.read(images[0])
    # An encrypted image of whole sectors; the hash ties it to the build that was checked.
    if not image or len(image) % BOOT_SECTOR or hashlib.sha256(image).hexdigest() != pin["autoexec_sha256"]:
        raise Refused(f"boot menu: {BOOT_IMAGE} does not match its SHA-256 pin")
    files[BOOT_IMAGE] = (image, 0o644)
    files[f"{docs}/BOOTMENU.txt"] = (bootmenu_text(pin, ident).encode(), 0o644)
    return {pin["asset"]: release, pin["source_asset"]: source}


def bootmenu_text(pin: dict[str, str], ident: dict) -> str:
    display = ident["DISPLAY_NAME"]
    return f"""Boot menu {pin['version']}

{BOOT_IMAGE} at the top level of the stick is the boot menu. It starts when the stick is inserted after the stock
software has reached its home screen. Selecting {display} plays the VHS transition: rolling tracking while {display}
starts, then static and a fade into HOME once its first frame is ready. It needs no setting.

This is the freesp16 boot menu (https://github.com/freesp16/bootmenu) with the {display} VHS transition. Some other boot
menus can start {display} too, without the transition. Copying the stick ZIP replaces the one on the stick, so save
yours first if you want to go back to it. Switching off with rear POWER needs boot menu v1.3.0 or later. The menu
checks POWER again before it switches the unit off, so letting go early can cancel that.

Optional settings go in {ident['NAME']}.conf beside {ident['NAME']}, one key=value on each line. The menu writes bootmenu.log and
bootmenu.last (the program started last) to the stick, and keeps your choices in bootmenu.conf.

Coming from hdslaveOS-SP16? Leave hdslaveos-sp16-data and hdslaveos-sp16.conf on the stick: this menu uses them until
there is a {ident['NAME']}-data of its own. Move the old program hdslaveos-sp16 off the stick, so the menu shows one sampler.

{BOOT_IMAGE}  SHA-256 {pin['autoexec_sha256']}
{pin['asset']}  SHA-256 {pin['zip_sha256']}
{release_url(pin, pin['asset'])}

Corresponding source, with its build scripts and license notices:
{pin['source_asset']}  SHA-256 {pin['source_sha256']}
{release_url(pin, pin['source_asset'])}

The boot menu is licensed under GPL-3.0-or-later (licenses/BOOTMENU-LICENSE.txt). The VHS additions are
AGPL-3.0-only (LICENSE).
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
    return f"""{display} {version} for the Pioneer DJ TORAIZ SP-16


INSTALL ON A NEW STICK

1. The stick must be FAT32. If it already is, go to step 2. FORMATTING ERASES THE WHOLE STICK, so copy your files off
   it first. A stick of 32 GB or less is easiest.
   Windows: right-click the stick in This PC, choose Format and set File system to FAT32.
   Mac: in Disk Utility choose View > Show All Devices, select the stick, click Erase, set Scheme to Master Boot Record
        and Format to MS-DOS (FAT).
   Linux: format it as FAT in Disks or the file manager.
2. Extract the ZIP on your computer.
3. Drag everything inside the extracted folder onto the stick, not into a folder on it. That is three items:
   {BOOT_IMAGE}   {name}   {PACKAGE_FOLDER}
4. Eject the stick.


START

1. Turn your speakers down. Switch the SP-16 on without the stick and wait for its usual home screen.
2. Insert the stick. A menu opens.
3. Turn SELECT to {display} and press it. The first start after an install or update takes a little longer.

To switch off, save your project, hold the rear POWER switch until the unit is off, and only then remove the stick.
To go back to the menu, hold SHIFT + BACK for 2 seconds. BACK twice then starts the stock software.
Nothing is installed on the SP-16. Without the stick it starts as it always did.


UPDATE

1. Do not format the stick: your projects are on it. Copy the whole stick to your computer as a backup.
2. Extract the new ZIP on your computer and look for the folder {PACKAGE_FOLDER} in it.
   NOT THERE? STOP. That ZIP is version 0.0.7 or older. On a Mac, dragging it onto your stick can delete your settings,
   older projects and plug-ins.
3. Drag {BOOT_IMAGE}, {name} and {PACKAGE_FOLDER} onto the stick, always all three. Choose Replace, or Merge if
   you are asked. Do not choose Keep Both.
4. Eject the stick. If the copy was interrupted, copy all three again.

Replacing is safe because none of the three holds anything of yours. Your files are in these folders, which the ZIP
does not contain:
   Projects   Samples   Presets   Plugins   {name}-data (settings, recovery copies and older projects: never delete it)
Never keep files of your own in {PACKAGE_FOLDER}: the next update can delete them.
If you used another boot menu, {BOOT_IMAGE} replaces it.


PLUG-INS

{plugins}
It puts them in Plugins when it starts. An update replaces a plug-in only when the file is an unchanged earlier version.
Any other plug-in stays as it is: to get the one from the ZIP instead, delete yours and copy the ZIP again. A plug-in
from this list that you delete comes back with the next update. The manuals are in {PACKAGE_FOLDER}/{BUNDLED_DOCS}.
PLUGINS.txt, beside this file, lists versions, file names and licenses.

To add a plug-in, extract its ZIP on your computer. If there is a Plugins folder in it, open that. Drag what is inside
into Plugins on the stick. Never drag a Plugins folder itself onto the stick: a Mac would replace all your plug-ins.


TIDY AN OLD STICK (optional)

{display} keeps the last versions that an update replaced in {name}-data/{name}/System/replaced-plugins. You can delete
that folder. On a stick from 0.0.7 or older you can also delete two folders on your computer:
   {name}-data/{name}-docs   the old manuals. Keep everything else in {name}-data
   {PLUGIN_DOCS:<{len(name) * 2 + 10}}   the old plug-in manuals, if you added none yourself


IF IT DOES NOT START

The stock software stays on the screen: check that the stick is FAT32 and that {BOOT_IMAGE} is not inside a folder.
The menu has no {display}: check that {name} is beside {BOOT_IMAGE}. If you use EMBER16 too, its menu does not list
{display}: copy {BOOT_IMAGE} from this ZIP again.
{display} says that plug-ins are missing: copy all three items again.
Still stuck? Report it at {repo}/issues with the file bootmenu.log from your stick.

The manual is at {repo}#readme


Find the source code at
{source}
"""


def build(app_path: pathlib.Path, directory: pathlib.Path, ident: dict) -> None:
    app = app_path.read_bytes()
    check_arm(app, str(app_path), (2, 3))
    check_app_info(app_path, ident)
    name = ident["NAME"]
    docs = f"{PACKAGE_FOLDER}/docs"
    pins = read_pins(pathlib.Path(os.environ.get("PINS") or ROOT / "tools" / "bundled-plugins.tsv"))
    files = {name: (app, 0o755), f"{docs}/INSTALL.txt": (install_text(ident, pins).encode(), 0o644),
             f"{PACKAGE_FOLDER}/{PACKAGE_NOTE}": (note_text(ident["DISPLAY_NAME"], name).encode(), 0o644)}
    for path, source in NOTICES.items():
        files[f"{docs}/{path}"] = ((ROOT / source).read_bytes(), 0o644)

    checks = f"{docs}/audio-check"
    files[f"{checks}/core3-ab.md"] = ((ROOT / "docs/core3-ab.md").read_bytes(), 0o644)
    files[f"{checks}/bench_sp16_codec.py"] = ((ROOT / "tests/bench/bench_sp16_codec.py").read_bytes(), 0o644)
    for profile in sorted((ROOT / "docs/core3-ab").glob("*.conf")):
        files[f"{checks}/core3-ab/{profile.name}"] = (profile.read_bytes(), 0o644)

    files[f"{PACKAGE_FOLDER}/MIDI/presets.tsv"] = ((ROOT / "resources/midi-guide/presets.tsv").read_bytes(), 0o644)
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
    files[f"{PACKAGE_FOLDER}/Chords/MIDI.tsv"] = (data, 0o644)
    plugins = {}
    files[f"{docs}/PLUGINS.txt"] = (add_plugins(plugins, pins).encode(), 0o644)
    retired = check_retired(ROOT / "tools" / "retired-plugins.tsv", plugins)
    waiting = plugins_to_install(plugins, pins, retired, read_table(ROOT / "tools" / "shipped-plugins.tsv", SHIPPED_COLUMNS),
                                 complete=not os.environ.get("PINS"))
    files.update((f"{PACKAGE_FOLDER}/{path}", entry) for path, entry in {**plugins, **waiting}.items()
                 if not path.startswith("Plugins/"))
    bootmenu = add_bootmenu(files, docs, ident)
    check_layout(sorted(files), name)

    when = stamp()
    stem = f"{name}-{ident['VERSION']}"
    zip_name = f"{stem}-stick.zip"
    checksum_name = f"{stem}.sha256"
    notices_name = f"{stem}-lv2-notices.txt"
    taken = {item.translate(ASCII_LOWER) for item in (name, zip_name, checksum_name, notices_name)}
    for item in bootmenu:
        if item.translate(ASCII_LOWER) in taken:
            raise Refused(f"boot menu: its release file {item} would replace a file of the package")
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
        for item, body in bootmenu.items():
            (staged / item).write_bytes(body)
        # Keep the two ISC notices available alongside the standalone executable.
        notices = b"\n\n".join(files[f"{docs}/{path}"][0].rstrip(b"\n") for path in LV2_NOTICES)
        (staged / notices_name).write_bytes(notices + b"\n")
        outputs = (name, zip_name, *bootmenu, notices_name)
        sums = [f"{hashlib.sha256((staged / item).read_bytes()).hexdigest()}  {item}\n" for item in outputs]
        (staged / checksum_name).write_text("".join(sums), encoding="utf-8")
        for item in (*outputs, checksum_name):
            (staged / item).replace(directory / item)
    print(f"{directory / zip_name}: {len(files)} files")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("program", nargs="?", type=pathlib.Path, help="unit build of the app")
    parser.add_argument("--identity", action="store_true", help="print the app's executable name and version")
    parser.add_argument("--source-url", action="store_true", help="print the corresponding source URL when available")
    parser.add_argument("--check-zip", type=pathlib.Path, metavar="ZIP",
                        help="check that copying a stick ZIP onto a stick cannot replace a folder with a user's files")
    args = parser.parse_args()
    try:
        ident = identity()
        if args.check_zip:
            with zipfile.ZipFile(args.check_zip) as archive:
                check_layout([info.orig_filename for info in archive.infolist()], ident["NAME"])
            print(f"{args.check_zip}: safe to copy onto a stick")
            return 0
        if args.identity:
            print(ident["NAME"], ident["VERSION"])
            return 0
        if args.source_url:
            print(source_url(ident))
            return 0
        program = args.program or ROOT / "deliverables" / "unit-armel" / ident["NAME"]
        directory = pathlib.Path(os.environ.get("PACKAGE_DIR") or ROOT / "deliverables" / "package")
        build(program, directory, ident)
    except (Refused, OSError, zipfile.BadZipFile) as error:
        print(f"stick-package: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
