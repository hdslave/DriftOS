#!/usr/bin/env bash
# After scripts/unit-build.sh, create the app executable, stick ZIP and SHA-256 file.
# Optionally pass a unit build other than the default. PACKAGE_DIR overrides deliverables/package/.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
exec python3 "$root/tools/stick-package.py" "$@"
