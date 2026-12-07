#!/usr/bin/env bash
# Builds the headless platform for the unit's ABI (ARMv7 armel/softfp NEON, glibc 2.13) in the toolchain container,
# checks that no binary needs a glibc symbol newer than 2.13, and runs every unit test and a 1 s boot under qemu-arm
# with the sysroot's own glibc. The kernel is the host's, so kernel-version specifics (3.0.101) are not covered.
#
#   scripts/armel-check.sh [toolchain image]      default: sp16-toolchain:v2-gcc13
#   scripts/armel-check.sh [toolchain image] --smoke    after scripts/unit-build.sh
# Smoke mode launches the packaged executable's command-line entry point and runs focused OS and panel/codec tests.
set -euo pipefail
image=${1:-sp16-toolchain:v2-gcc13}
mode=${2:-}
if [[ -n "$mode" && "$mode" != --smoke ]] || [[ $# -gt 2 ]]; then
  echo "usage: $0 [toolchain image] [--smoke]" >&2
  exit 2
fi
root=$(cd "$(dirname "$0")/.." && pwd)
docker run --rm -v "$root":/w -w /w -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" -e CHECK_MODE="$mode" "$image" sh -ec '
  trap "chown -R \$HOST_UID:\$HOST_GID build/armel-headless" EXIT
  cmake --preset armel-headless >/dev/null
  if [ "$CHECK_MODE" = --smoke ]; then
    unit=deliverables/unit-armel/hdslaveos-sp16
    test -x "$unit" || { echo "Run scripts/unit-build.sh first" >&2; exit 1; }
    export QEMU_CPU=cortex-a9
    sysroot=/opt/sp16/sysroot
    qemu-arm -L "$sysroot" "$unit" --help >/tmp/hdslaveos-unit-help.txt
    grep "^usage: hdslaveos-sp16 " /tmp/hdslaveos-unit-help.txt

    cmake --build --preset armel-headless --parallel 4 --target tests_base_os tests_platform_imx6
    os_tests=build/armel-headless/tests/tests_base_os
    panel_tests=build/armel-headless/tests/tests_platform_imx6
    sh toolchain/check-glibc.sh "$os_tests" "$panel_tests"
    qemu-arm -L "$sysroot" "$os_tests" "InputFile:*,OpenDirectory:*,Fpu:*"
    qemu-arm -L "$sysroot" "$panel_tests" "imx6 touch:*,imx6 strip:*,imx6 codec:*,imx6 codec simd:*"
    exit 0
  fi
  cmake --build --preset armel-headless
  sh toolchain/check-glibc.sh build/armel-headless/src/app/hdslaveos-sp16 build/armel-headless/tests/tests_*[!.cmake] \
    build/armel-headless/tests/golden/tests_golden
  command -v qemu-arm >/dev/null || { apt-get update >/dev/null && apt-get install -y --no-install-recommends qemu-user >/dev/null; } # images before v2
  status=0
  ulimit -c 0 # the crash-isolation tests crash a probe on purpose: no qemu core files in the tree
  # The CLAP scanner tests spawn the probe as a child: under qemu-user it runs through the emulator.
  export FREESP16_QEMU=$(command -v qemu-arm) FREESP16_QEMU_SYSROOT=/opt/sp16/sysroot
  # tests_golden runs every committed golden case bit-exact (parity) on the NEON build.
  for t in build/armel-headless/tests/tests_* build/armel-headless/tests/golden/tests_golden; do
    case "$t" in *.cmake) continue;; esac
    printf "%-48s " "$t"
    qemu-arm -L /opt/sp16/sysroot "$t" >/tmp/out.txt 2>&1 && grep -E "^(All tests passed|test cases:)" /tmp/out.txt || { status=1; cat /tmp/out.txt; }
  done
  qemu-arm -L /opt/sp16/sysroot build/armel-headless/src/app/hdslaveos-sp16 --run_seconds=1 --audio_device=null | tail -1
  # Project open/save under emulation (not the A9 timing: the unit measures that, HIL), the round trip on the ABI.
  qemu-arm -L /opt/sp16/sysroot build/armel-headless/tests/bench_project 1 /tmp/bench || status=1
  # The FX and engine benches on the ABI (smoke: timings under qemu are relative only; the unit enforces, HIL).
  for b in bench_fx bench_engine; do
    qemu-arm -L /opt/sp16/sysroot build/armel-headless/tests/$b 0 /tmp/bench/$b >/tmp/$b.txt 2>&1 || { status=1; cat /tmp/$b.txt; }
    printf "%-48s %s lines\n" "$b" "$(grep -c "^BENCH " /tmp/$b.txt)"
  done
  exit $status'
