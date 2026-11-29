#!/usr/bin/env python3
"""Lay out the app and its bundled plug-ins as a USB stick, and zip it (the stick package of scripts/stick-package.sh).

  tools/bundle-plugins.py --app deliverables/unit-armel/hdslaveos-sp16 --out deliverables/package/hdslaveos-sp16-<version>-stick.zip
                          [--pins tools/bundled-plugins.tsv] [--cache build/plugins] [--from DIR] [--offline]
  tools/bundle-plugins.py --list                    print the pinned plug-ins (no network, no files written)
  tools/bundle-plugins.py --identity                print the app's name and version (project() in CMakeLists.txt)

The app is the unit build (scripts/unit-build.sh): a 32-bit little-endian soft-float EABI5 ARM executable whose
app-info note (tools/gen/gen_app_info.py) carries the version of project() in the top CMakeLists.txt, so the package is
never named after a version the program is not.

Each row of the pin list names one SP-16 release asset of a plug-in's own GitHub repository by its asset id, with the
SHA-256 of the ZIP and of the .clap inside it. The ZIP comes from --from DIR (any *.zip there with that SHA-256), from
the cache, or is downloaded from the GitHub API (GITHUB_TOKEN is sent to api.github.com only, if set). Both hashes
must match, the ZIP must hold exactly one .clap, and that .clap must be a 32-bit little-endian soft-float EABI5 ARM
shared object, like the app.

The release ZIPs are laid out for the stick root. Plug-ins go to Plugins/ at the root, named after no app, so every
app on the stick that hosts CLAP plug-ins the same way finds them (their user presets: Presets/Plugins/). A ZIP holds
the .clap in Plugins/ and its documentation in Plugins/<folder>/ or in a folder of its own at the root; the layout of
earlier releases, the .clap in <app>-data/<app>/Plugins/ and documentation in <app>-data/<folder>/, is moved to
Plugins/ and Plugins/<folder>/. A ZIP may not write a file at the stick root, into apps/, into an app's own data
(projects, samples, settings), into Presets/ (the users' presets), over another plug-in's file, or outside the stick
(absolute paths, "..", links).

The output ZIP is reproducible: sorted entries, one timestamp (SOURCE_DATE_EPOCH, else the HEAD commit's time).
Exit 0: written; 1: a check failed (nothing written); 2: bad arguments or pin list.
"""
from __future__ import annotations

import argparse
import hashlib
import io
import os
import pathlib
import re
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.request
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
COLUMNS = ("plugin", "version", "repository", "tag", "asset", "zip_sha256", "clap_sha256")
MAX_ZIP = 200 * 1024 * 1024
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
        print("bundle-plugins: incomplete application identity in CMakeLists.txt", file=sys.stderr)
        raise SystemExit(2)
    name, version = project.groups()
    return {"NAME": name, "DISPLAY_NAME": display[1], "VERSION": version, "APP_ID": app_id[1],
            "ENV_PREFIX": name.upper().replace("-", "_")}


# ---- the pin list -------------------------------------------------------------------------------------------------

def bad_pins(message: str):
    print(f"bundle-plugins: {message}", file=sys.stderr)
    raise SystemExit(2)


def read_pins(path: pathlib.Path) -> list[dict]:
    pins, seen = [], set()
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        fields = line.split("\t")
        if len(fields) != len(COLUMNS):
            bad_pins(f"{path}:{number}: {len(fields)} tab-separated fields, want {len(COLUMNS)}: "
                             + " ".join(COLUMNS))
        pin = dict(zip(COLUMNS, (f.strip() for f in fields)))
        for key in ("zip_sha256", "clap_sha256"):
            if len(pin[key]) != 64 or any(c not in "0123456789abcdef" for c in pin[key]):
                bad_pins(f"{path}:{number}: {key} must be 64 lowercase hex digits")
        if not pin["asset"].isdigit() or pin["repository"].count("/") != 1:
            bad_pins(f"{path}:{number}: asset must be a GitHub asset id and repository owner/name")
        if pin["plugin"] in seen:
            bad_pins(f"{path}:{number}: {pin['plugin']} is pinned twice")
        seen.add(pin["plugin"])
        pin["line"] = number
        pins.append(pin)
    if not pins:
        bad_pins(f"{path}: no plug-ins pinned")
    return pins


# ---- getting a release ZIP ----------------------------------------------------------------------------------------

def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class _NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):  # the redirect is followed by hand, without the token
        return None


def download(pin: dict) -> bytes:
    url = f"https://api.github.com/repos/{pin['repository']}/releases/assets/{pin['asset']}"
    headers = {"Accept": "application/octet-stream", "User-Agent": "bundle-plugins"}
    if os.environ.get("GITHUB_TOKEN"):
        headers["Authorization"] = f"Bearer {os.environ['GITHUB_TOKEN']}"
    opener = urllib.request.build_opener(_NoRedirect)
    try:
        response = opener.open(urllib.request.Request(url, headers=headers), timeout=60)
    except urllib.error.HTTPError as e:
        if e.code not in (301, 302, 303, 307, 308) or not e.headers.get("Location"):
            raise Refused(f"{pin['plugin']}: {url}: HTTP {e.code}") from None
        response = urllib.request.urlopen(
            urllib.request.Request(e.headers["Location"], headers={"User-Agent": "bundle-plugins"}), timeout=120)
    data = response.read(MAX_ZIP + 1)
    if len(data) > MAX_ZIP:
        raise Refused(f"{pin['plugin']}: {url}: larger than {MAX_ZIP} bytes")
    return data


def fetch(pin: dict, cache: pathlib.Path, local: pathlib.Path | None, offline: bool) -> tuple[bytes, str]:
    want = pin["zip_sha256"]
    if local is not None:
        for candidate in sorted(local.rglob("*.zip")):
            data = candidate.read_bytes()
            if sha256(data) == want:
                return data, str(candidate)
    cached = cache / f"{want}.zip"
    if cached.is_file():
        data = cached.read_bytes()
        if sha256(data) == want:
            return data, str(cached)
    if offline:
        raise Refused(f"{pin['plugin']} {pin['version']}: no ZIP with SHA-256 {want} here, and --offline")
    data = download(pin)
    got = sha256(data)
    if got != want:
        raise Refused(f"{pin['plugin']} {pin['version']}: the downloaded ZIP's SHA-256 is {got}, the pin says {want}")
    cache.mkdir(parents=True, exist_ok=True)
    cached.write_bytes(data)
    return data, f"{pin['repository']} {pin['tag']} asset {pin['asset']}"


# ---- checking and laying out ----------------------------------------------------------------------------------------

def check_arm(data: bytes, what: str, kinds: tuple[int, ...]) -> None:
    if len(data) < 52 or data[:4] != b"\x7fELF":
        raise Refused(f"{what}: not an ELF file")
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    (e_flags,) = struct.unpack_from("<I", data, 36)
    if data[4] != 1 or data[5] != 1 or e_machine != 40:
        raise Refused(f"{what}: not 32-bit little-endian ARM")
    if e_type not in kinds:
        raise Refused(f"{what}: ELF type {e_type}, want {' or '.join(map(str, kinds))}")
    if e_flags & 0xFF000000 != EF_ARM_EABI_VER5 or e_flags & EF_ARM_ABI_FLOAT_HARD:
        raise Refused(f"{what}: ELF flags {e_flags:#x}, want EABI5 soft-float (the instrument's ABI)")


def check_app_info(app: pathlib.Path, ident: dict) -> None:
    """The app-info note, read as the boot menu reads it (tools/gen/gen_app_info.py --check), must carry `version`."""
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


def place(member: str, name: str) -> tuple[str, bool]:
    """Where a release ZIP's member goes on the stick, and whether it is a plug-in."""
    parts = member.split("/")
    if member.startswith("/") or "\\" in member or any(p in ("", ".", "..") for p in parts):
        raise Refused(f"{member}: not a plain relative path")
    if parts[0] == "Plugins" and len(parts) >= 2:  # the shared plug-in folder
        return member, parts[-1].endswith(".clap")  # the app scans it recursively: every .clap in it is a plug-in
    if parts[0].endswith("-data") and len(parts) >= 2:  # the layout of earlier releases, moved to Plugins/
        own = parts[0][: -len("-data")]
        if parts[1] == own:  # the app's own data: projects, samples, settings. A plug-in may add to Plugins/ only
            if len(parts) < 4 or parts[2] != "Plugins":
                raise Refused(f"{member}: inside the app's data, outside Plugins/")
            return "/".join(["Plugins", *parts[3:]]), parts[-1].endswith(".clap")
        return "/".join(["Plugins", *parts[1:]]), False  # its documentation, beside it
    if len(parts) == 1:
        raise Refused(f"{member}: a file at the stick's root")
    if parts[0].lower() in ("apps", name.lower(), "presets"):
        raise Refused(f"{member}: inside {parts[0]}/, which the boot menu, the app or the user owns")
    return member, False


def unpack(pin: dict, data: bytes, name: str) -> tuple[dict[str, tuple[bytes, int]], str]:
    files: dict[str, tuple[bytes, int]] = {}
    clap = None
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        for info in z.infolist():
            if info.is_dir():
                continue
            mode = (info.external_attr >> 16) & 0o170000
            if mode not in (0, 0o100000):
                raise Refused(f"{pin['plugin']}: {info.filename}: not a regular file")
            path, is_clap = place(info.filename, name)
            if path in files:
                raise Refused(f"{pin['plugin']}: {info.filename} twice")
            body = z.read(info)
            if info.filename.endswith(".clap"):
                if not is_clap or clap is not None:
                    raise Refused(f"{pin['plugin']}: a .clap outside Plugins/, or more than one")
                clap = path
            files[path] = (body, 0o755 if is_clap else 0o644)
    if clap is None:
        raise Refused(f"{pin['plugin']}: no .clap in its ZIP")
    got = sha256(files[clap][0])
    if got != pin["clap_sha256"]:
        raise Refused(f"{pin['plugin']}: {clap.rsplit('/', 1)[-1]} SHA-256 {got}, the pin says {pin['clap_sha256']}")
    check_arm(files[clap][0], f"{pin['plugin']}: {clap}", (3,))
    return files, clap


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


def texts(ident: dict, pins: list[dict], placed: list[tuple[dict, str, list[str]]]) -> dict[str, bytes]:
    name, display, version = ident["NAME"], ident["DISPLAY_NAME"], ident["VERSION"]
    install = f"""{display} {version} for the SP-16 (armel, glibc 2.13), with its plug-ins.

Unzip this archive at the root of a FAT32 USB stick, next to the boot menu's autoexec.bin (the bootmenu project).
Keep the file name {name} exactly, without an extension. The plug-ins go to Plugins/ at the stick's root, shared
with any other app on the stick that hosts CLAP plug-ins the same way; a plug-in of the same file name is replaced.
User presets are kept in Presets/Plugins/, and projects, samples and settings in {name}-data/; they stay as they
are. For migration from hdslaveOS-16's freesp16 executable, see the project README.
Plug the stick into the instrument once its own software is running and choose {display} in the boot menu. Nothing
is written to the instrument's firmware; the app's data goes to {name}-data/ on the stick.

Instruments: set a track's TRACK TYPE to PLUGIN, then SELECT PLUGIN and OPEN UI in its TRACK MENU. Effects: choose
PLUGIN as an insert, SEND or MASTER effect, then the plug-in in SELECT EFFECT PLUGIN. PLUGINS.txt lists each
plug-in, its version, its source and its hashes; each plug-in's documentation and licences are in the folder named
there.
Settings: key=value lines in {name}.conf on the stick (passed as {ident['ENV_PREFIX']}_<KEY> variables).
"""
    lines = [f"Plug-ins packaged with {display} {version}. Each is the SP-16 build of the plug-in's own release,",
             "pinned by SHA-256. Its documentation and licence texts are in the folders listed under it.", ""]
    for pin, clap, docs in placed:
        lines += [f"{pin['plugin']} {pin['version']}",
                  f"  release   https://github.com/{pin['repository']}/releases/tag/{pin['tag']}",
                  f"  ZIP       SHA-256 {pin['zip_sha256']}",
                  f"  plug-in   {clap}",
                  f"            SHA-256 {pin['clap_sha256']}"]
        lines += [f"  docs      {d}/" for d in docs] or ["  docs      (none)"]
        lines.append("")
    docs = f"{name}-data/{name}-docs"
    out = {f"{docs}/INSTALL.txt": install.encode(), f"{docs}/PLUGINS.txt": "\n".join(lines).encode()}
    for src, dst in (("LICENSE", "LICENSE"), ("LICENSING.md", "LICENSING.md"), ("THIRD_PARTY.md", "THIRD_PARTY.md"),
                     ("LICENSE-hdslave-plugins.txt", "LICENSE-hdslave-plugins.txt"),
                     ("third_party/clap/LICENSE", "CLAP-LICENSE.txt")):
        out[f"{docs}/{dst}"] = (ROOT / src).read_bytes()
    return out


def build(args: argparse.Namespace) -> int:
    ident = identity()
    name = ident["NAME"]
    pins = read_pins(args.pins)
    if not args.app.is_file():
        raise Refused(f"{args.app}: no such file (scripts/unit-build.sh makes deliverables/unit-armel/{name})")
    app = args.app.read_bytes()
    check_arm(app, str(args.app), (2, 3))
    check_app_info(args.app, ident)
    stick: dict[str, tuple[bytes, int]] = {name: (app, 0o755)}
    owner: dict[str, str] = {name: "the app"}
    placed = []
    for pin in pins:
        data, source = fetch(pin, args.cache, args.local, args.offline)
        files, clap = unpack(pin, data, name)
        for path in files:
            if path in stick:
                raise Refused(f"{pin['plugin']}: {path} is also {owner[path]}'s")
            owner[path] = pin["plugin"]
        stick.update(files)
        docs = sorted({"/".join(p.split("/")[:2] if p.startswith("Plugins/") else p.split("/")[:1])
                       for p in files if p != clap})
        placed.append((pin, clap, docs))
        print(f"  {pin['plugin']:<14} {pin['version']:<14} {clap}  {pin['clap_sha256'][:12]}  from {source}")
    for path, body in texts(ident, pins, placed).items():
        if path in stick:
            raise Refused(f"{path} is also {owner[path]}'s")
        stick[path] = (body, 0o644)

    when = stamp()
    args.out.parent.mkdir(parents=True, exist_ok=True)
    partial = args.out.with_name(args.out.name + ".partial")
    with zipfile.ZipFile(partial, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for path in sorted(stick):
            body, mode = stick[path]
            info = zipfile.ZipInfo(path, when)
            info.create_system = 3
            info.external_attr = (0o100000 | mode) << 16
            info.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(info, body, compresslevel=9)
    partial.replace(args.out)
    print(f"{args.out}: {len(stick)} files, {len(pins)} plug-ins, SHA-256 {sha256(args.out.read_bytes())}")
    return 0


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--app", type=pathlib.Path, help="the unit build of the app (deliverables/unit-armel/<name>)")
    p.add_argument("--out", type=pathlib.Path, help="the stick ZIP to write")
    p.add_argument("--pins", type=pathlib.Path, default=ROOT / "tools" / "bundled-plugins.tsv")
    p.add_argument("--cache", type=pathlib.Path, default=ROOT / "build" / "plugins")
    p.add_argument("--from", dest="local", type=pathlib.Path, help="a folder holding the release ZIPs")
    p.add_argument("--offline", action="store_true", help="never download; take the ZIPs from --from or the cache")
    p.add_argument("--list", action="store_true", help="print the pinned plug-ins and stop")
    p.add_argument("--identity", action="store_true", help="print the app's name and version and stop")
    args = p.parse_args()
    if args.identity:
        ident = identity()
        print(ident["NAME"], ident["VERSION"])
        return 0
    if args.list:
        for pin in read_pins(args.pins):
            release = f"https://github.com/{pin['repository']}/releases/tag/{pin['tag']}"
            print(f"{pin['plugin']}\t{pin['version']}\t{release}")
        return 0
    if args.app is None or args.out is None:
        p.error("--app and --out are required")
    if args.local is not None and not args.local.is_dir():
        p.error(f"--from {args.local}: not a folder")
    try:
        return build(args)
    except Refused as e:
        print(f"bundle-plugins: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
