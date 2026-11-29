#!/usr/bin/env bash
# Packages the unit build for a release (after scripts/unit-build.sh), in deliverables/package/:
#   hdslaveos-sp16                        the program as the boot menu runs it (copy it next to the boot menu's autoexec.bin)
#   hdslaveos-sp16-<version>-stick.zip    the USB stick: the program and the CLAP plug-ins pinned in tools/bundled-plugins.tsv
#                                   in Plugins/, with their documentation and licences, to unzip at the stick's root
#                                   (tools/bundle-plugins.py; reproducible: SOURCE_DATE_EPOCH, else HEAD's commit time)
#   hdslaveos-sp16-<version>.sha256       the SHA-256 of both
# <version> is project() in CMakeLists.txt; the program's app-info note must carry the same one.
#
#   scripts/stick-package.sh [program]        default: deliverables/unit-armel/hdslaveos-sp16
#
# Environment: PLUGINS_FROM=<dir> takes the plug-ins' release ZIPs from a folder (any *.zip there with a pinned
# SHA-256), OFFLINE=1 never downloads (the ZIPs come from PLUGINS_FROM or the cache, build/plugins), PINS=<file> takes
# another pin list, PACKAGE_DIR=<dir> writes elsewhere. Otherwise the ZIPs are downloaded from the plug-ins' GitHub
# releases (GITHUB_TOKEN is used if set); each is checked against its pinned SHA-256 either way. Contains only this
# project's program and texts and the pinned plug-ins: no firmware.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
bundle=$root/tools/bundle-plugins.py
read -r name version < <(python3 "$bundle" --identity) || true
[ -n "${version:-}" ] || { echo "stick-package: no name and version from $bundle --identity" >&2; exit 2; }
program=${1:-$root/deliverables/unit-armel/$name}
out=${PACKAGE_DIR:-$root/deliverables/package}
[ -f "$program" ] || { echo "stick-package: no $program: run scripts/unit-build.sh first" >&2; exit 1; }
stem=$name-$version
options=()
[ -z "${PINS:-}" ] || options+=(--pins "$PINS")
[ -z "${PLUGINS_FROM:-}" ] || options+=(--from "$PLUGINS_FROM")
[ "${OFFLINE:-0}" = 0 ] || options+=(--offline)
if command -v sha256sum >/dev/null; then sum=(sha256sum); else sum=(shasum -a 256); fi
mkdir -p "$out"
rm -f "$out/$name" "$out/$stem-stick.zip" "$out/$stem.sha256"
python3 "$bundle" --app "$program" --out "$out/$stem-stick.zip" ${options[@]+"${options[@]}"}
cp "$program" "$out/$name"
chmod 755 "$out/$name"
(cd "$out" && "${sum[@]}" "$name" "$stem-stick.zip") > "$out/$stem.sha256"
ls -l "$out"
