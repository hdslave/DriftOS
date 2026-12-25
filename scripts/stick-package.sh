#!/usr/bin/env bash
# After scripts/unit-build.sh, create the release ZIPs, the app executable and the SHA-256 file.
# Optionally pass a unit build other than the default. PACKAGE_DIR overrides deliverables/package/.
set -euo pipefail
job_hook="${SP16_JOB_HOOK:-${HOME:-}/Library/Application Support/hdslave-development/test-job.sh}"
if [ -r "$job_hook" ]; then
    . "$job_hook"
    sp16_test_job "$(cd "$(dirname "$0")/.." && pwd -P)"  -- "$(cd "$(dirname "$0")" && pwd -P)/${0##*/}" "$@"
fi
root=$(cd "$(dirname "$0")/.." && pwd)
exec python3 "$root/tools/stick-package.py" "$@"
