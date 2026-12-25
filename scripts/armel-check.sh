#!/usr/bin/env bash
# Builds the headless platform for the unit's ABI (ARMv7 armel/softfp NEON, glibc 2.13) in the toolchain container,
# checks that no binary needs a glibc symbol newer than 2.13, and runs every unit test and a 1 s boot under qemu-arm
# with the sysroot's own glibc. The kernel is the host's, so kernel-version specifics (3.0.101) are not covered.
#
#   scripts/armel-check.sh [toolchain image]      default: sp16-toolchain:v2-gcc13
#   scripts/armel-check.sh [toolchain image] --smoke    after scripts/unit-build.sh
# Smoke mode checks the packaged executable's command-line entry point and runs selected OS tests and the i.MX6 suite.
set -euo pipefail
job_slots=exclusive
if [ "${2:-}" = --smoke ]; then job_slots=shared; fi
job_hook="${SP16_JOB_HOOK:-${HOME:-}/Library/Application Support/hdslave-development/test-job.sh}"
if [ -r "$job_hook" ]; then
    . "$job_hook"
    sp16_test_job "$(cd "$(dirname "$0")/.." && pwd -P)" --colima "$job_slots" -- "$(cd "$(dirname "$0")" && pwd -P)/${0##*/}" "$@"
fi
image=${1:-sp16-toolchain:v2-gcc13}
mode=${2:-}
if [[ -n "$mode" && "$mode" != --smoke ]] || [[ $# -gt 2 ]]; then
  echo "usage: $0 [toolchain image] [--smoke]" >&2
  exit 2
fi
root=$(cd "$(dirname "$0")/.." && pwd)
docker run --rm -v "$root":/w -w /w -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" -e CMAKE_BUILD_PARALLEL_LEVEL -e CHECK_MODE="$mode" "$image" sh -ec '
  trap "chown -R \$HOST_UID:\$HOST_GID build/armel-headless" EXIT
  cmake --preset armel-headless >/dev/null
  command -v qemu-arm >/dev/null || { apt-get update >/dev/null && apt-get install -y --no-install-recommends qemu-user >/dev/null; } # images before v2
  export FREESP16_QEMU=$(command -v qemu-arm) FREESP16_QEMU_SYSROOT=/opt/sp16/sysroot
  if [ "$CHECK_MODE" = --smoke ]; then
    unit=deliverables/unit-armel/driftos
    test -x "$unit" || { echo "Run scripts/unit-build.sh first" >&2; exit 1; }
    export QEMU_CPU=cortex-a9
    sysroot=/opt/sp16/sysroot
    qemu-arm -L "$sysroot" "$unit" --help >/tmp/driftos-unit-help.txt
    grep "^usage: driftos " /tmp/driftos-unit-help.txt

    cmake --build --preset unit-armel --parallel 2 --target test_deck_audio
    timeout 15 qemu-arm -L "$sysroot" build/unit-armel/test_deck_audio

    cmake --build --preset armel-headless --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-4}" --target tests_base_os tests_platform_imx6 sp16_example_synth
    scan_dir=$(mktemp -d)
    mkdir "$scan_dir/Plugins"
    cp build/armel-headless/tests/clap-fixtures/sp16_example_synth.clap "$scan_dir/Plugins/"
    XDG_CACHE_HOME="$scan_dir/cache" qemu-arm -L "$sysroot" "$unit" --clap-scan "$scan_dir/Plugins" >"$scan_dir/result"
    grep -F "1 usable plug-ins, 1 probed now" "$scan_dir/result"

    os_tests=build/armel-headless/tests/tests_base_os
    panel_tests=build/armel-headless/tests/tests_platform_imx6
    sh toolchain/check-glibc.sh "$os_tests" "$panel_tests"
    qemu-arm -L "$sysroot" "$os_tests" "InputFile:*,OpenDirectory:*,Fpu:*"
    qemu-arm -L "$sysroot" "$panel_tests"
    exit 0
  fi
  cmake --build --preset armel-headless
  sh toolchain/check-glibc.sh build/armel-headless/src/app/driftos
  status=0
  ulimit -c 0 # the crash-isolation tests crash a probe on purpose: no qemu core files in the tree
  # tests_golden runs every committed golden case bit-exact (parity) on the NEON build. The programs run side by side,
  # the longest first: one after another they took up to two hours on a GitHub runner. One processor stays free, because
  # some tests watch the clock.
  jobs=$(($(nproc) - 1))
  [ "$jobs" -le 3 ] || jobs=3
  [ "$jobs" -ge 1 ] || jobs=1
  tests=build/armel-headless/tests
  for t in "$tests"/tests_audio "$tests"/tests_app "$tests"/tests_engine "$tests"/tests_domain "$tests"/tests_* "$tests"/golden/tests_golden; do
    case "$t" in *.cmake) continue;; esac
    echo "$t"
  done | awk "!seen[\$0]++" | xargs -P "$jobs" -n 1 sh toolchain/run-arm-test.sh || status=1
  if qemu-arm -L /opt/sp16/sysroot build/armel-headless/src/app/driftos --run_seconds=1 --audio_device=null >/tmp/out.txt 2>&1; then
    tail -1 /tmp/out.txt
  else
    cat /tmp/out.txt
    status=1
  fi
  # Project open/save under emulation (not the A9 timing: the unit measures that, HIL), the round trip on the ABI.
  qemu-arm -L /opt/sp16/sysroot build/armel-headless/tests/bench_project 1 /tmp/bench || status=1
  # The FX and engine benches on the ABI (smoke: timings under qemu are relative only; the unit enforces, HIL).
  for b in bench_fx bench_engine; do
    qemu-arm -L /opt/sp16/sysroot build/armel-headless/tests/$b 0 /tmp/bench/$b >/tmp/$b.txt 2>&1 || { status=1; cat /tmp/$b.txt; }
    printf "%-48s %s lines\n" "$b" "$(grep -c "^BENCH " /tmp/$b.txt)"
  done
  exit $status'
