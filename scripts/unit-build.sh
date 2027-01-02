#!/usr/bin/env bash
# Builds the SP-16 application (APP_PLATFORM=imx6, preset unit-armel: armel/softfp NEON, glibc 2.13, Release, no tests)
# in the toolchain container and checks that it needs no glibc symbol newer than 2.13. The binary is
# build/unit-armel/src/app/driftos (with debug info); the stripped copy for the stick is
# deliverables/unit-armel/driftos (cmake/Deliverables.cmake). Running it needs the unit (or the emulator), not qemu
# alone.
#
#   scripts/unit-build.sh [toolchain image] [-jN]      defaults: sp16-toolchain:v2-gcc13, -j4
set -euo pipefail
case ${2:-} in
    ""|-j[123]) job_slots=shared ;;
    *) job_slots=exclusive ;;
esac
job_hook="${SP16_JOB_HOOK:-${HOME:-}/Library/Application Support/hdslave-development/test-job.sh}"
if [ -r "$job_hook" ]; then
    . "$job_hook"
    sp16_test_job "$(cd "$(dirname "$0")/.." && pwd -P)" --colima "$job_slots" -- "$(cd "$(dirname "$0")" && pwd -P)/${0##*/}" "$@"
fi
image=${1:-sp16-toolchain:v2-gcc13}
jobs=${2:--j${SP16_JOB_BUILD_JOBS:-4}}
root=$(cd "$(dirname "$0")/.." && pwd)
docker run --rm -v "$root":/w -w /w -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" -e JOBS="$jobs" \
  -e SP16_RELEASE_SUFFIX -e DRIFTOS_SOURCE_URL -e GITHUB_REPOSITORY -e GITHUB_REF -e GITHUB_SHA "$image" sh -ec '
  trap "chown -R \$HOST_UID:\$HOST_GID build/unit-armel deliverables 2>/dev/null || true; chown \$HOST_UID:\$HOST_GID build 2>/dev/null || true" EXIT
  cmake --preset unit-armel >/dev/null
  cmake --build --preset unit-armel -- $JOBS
  sh toolchain/check-glibc.sh build/unit-armel/src/app/driftos
  # Keep a development build usable while a host change is under review.
  # Bind the shared revision to this stripped binary, outside the stick package.
  if ! audio=$(python3 -B tools/lint/check_audio_sync.py --id DriftOS .); then
    audio=unverified
  fi
  echo "Shared audio $audio"
  # Keep the EXIT trap in /w so it can return the outputs to the host user.
  (
    cd deliverables/unit-armel
    { echo "# Shared audio $audio"; sha256sum driftos; } > driftos.audio.tmp
    mv driftos.audio.tmp driftos.audio
  )'
