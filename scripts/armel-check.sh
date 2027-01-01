#!/usr/bin/env bash
# Builds the headless platform for the unit's ABI (ARMv7 armel/softfp NEON, glibc 2.13) in the toolchain container,
# checks that no binary needs a glibc symbol newer than 2.13, and runs every unit test and a 1 s boot under qemu-arm
# with the sysroot's own glibc. The kernel is the host's, so kernel-version specifics (3.0.101) are not covered.
#
#   scripts/armel-check.sh [toolchain image]      default: sp16-toolchain:v2-gcc13
#   scripts/armel-check.sh [toolchain image] --smoke    after scripts/unit-build.sh
# Smoke mode checks the packaged executable's command-line entry point and runs selected OS tests and the i.MX6 suite.
#
# The test programs run in parts, side by side: as many as CMAKE_BUILD_PARALLEL_LEVEL says, else one a processor. For
# several machines, ARM_PART=1/3 (2/3, 3/3) runs every third part here. The first of them also runs what is no test
# program. ARM_BUILD_ONLY=1 stops after the build, and ARM_CCACHE=<folder in the checkout> keeps compiled files there.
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
part=${ARM_PART:-1/1}
[[ "$part" =~ ^([1-9][0-9]*)/([1-9][0-9]*)$ ]] && [ "${BASH_REMATCH[1]}" -le "${BASH_REMATCH[2]}" ] ||
  { echo "$0: ARM_PART=$part is not a part like 1/3" >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd)
settings=(-e CMAKE_BUILD_PARALLEL_LEVEL -e CHECK_MODE="$mode" -e PART="${part%/*}" -e PARTS="${part#*/}"
  -e BUILD_ONLY="${ARM_BUILD_ONLY:-}")
if [ -n "${ARM_CCACHE:-}" ]; then
  # Every source is preprocessed for the look-up (CCACHE_NODIRECT): by its list of headers alone, ccache misses a new
  # header that hides another one of its name.
  settings+=(-e CMAKE_C_COMPILER_LAUNCHER=ccache -e CMAKE_CXX_COMPILER_LAUNCHER=ccache -e CCACHE_DIR="/w/$ARM_CCACHE"
    -e CCACHE_COMPILERCHECK=content -e CCACHE_NODIRECT=1 -e CCACHE_MAXSIZE)
fi
docker run --rm -v "$root":/w -w /w -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" "${settings[@]}" "$image" sh -ec '
  trap "chown -R \$HOST_UID:\$HOST_GID build/armel-headless \${CCACHE_DIR:-}" EXIT
  if [ "${CMAKE_CXX_COMPILER_LAUNCHER:-}" = ccache ] && ! command -v ccache >/dev/null; then
    { apt-get update && apt-get install -y --no-install-recommends ccache; } >/dev/null
  fi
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
  [ -z "$BUILD_ONLY" ] || exit 0
  status=0
  ulimit -c 0 # the crash-isolation tests crash a probe on purpose: no qemu core files in the tree
  # tests_golden runs every committed golden case bit-exact (parity) on the NEON build. Every program runs in parts of a
  # few test cases, side by side: one after another they took two hours on a GitHub runner. The programs with the longest
  # cases come first, in the smallest parts. The cases tagged [serial] (tests/CMakeLists.txt) watch the clock, so they
  # run after the others, one program at a time.
  tests=build/armel-headless/tests
  parts=/tmp/arm-parts
  mkdir -p /tmp/arm-results
  for t in "$tests"/tests_audio "$tests"/tests_services "$tests"/tests_app "$tests"/tests_domain "$tests"/tests_* "$tests"/golden/tests_golden; do
    case "$t" in *.cmake) continue;; esac
    echo "$t"
  done | awk "!seen[\$0]++" >/tmp/arm-programs
  while read -r t; do
    case "$t" in */tests_audio|*/tests_services) cases=1;; */tests_domain) cases=6;; *) cases=10;; esac
    sh toolchain/check-glibc.sh "$t" >/tmp/out.txt 2>&1 || { cat /tmp/out.txt; status=1; }
    all=$(qemu-arm -L /opt/sp16/sysroot "$t" --list-tests --verbosity quiet | wc -l)
    alone=$(qemu-arm -L /opt/sp16/sysroot "$t" "[serial]" --list-tests --verbosity quiet | wc -l)
    [ "$all" -gt 0 ] || { echo "$t lists no test"; status=1; }
    count=$(((all - alone + cases - 1) / cases))
    i=0
    while [ "$i" -lt "$count" ]; do echo "$t ~[serial] $count $i"; i=$((i + 1)); done >>"$parts"
    [ "$alone" = 0 ] || echo "$t [serial] 1 0" >>"$parts.alone"
    echo "$t $all" >>"$parts.cases"
  done </tmp/arm-programs
  touch "$parts.alone"
  mine() { awk -v part="$PART" -v parts="$PARTS" "NR % parts == part % parts" "$1"; }
  jobs=${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc)}
  mine "$parts" | xargs -P "$jobs" -L 1 sh toolchain/run-arm-test.sh || status=1
  mine "$parts.alone" | xargs -r -L 1 sh toolchain/run-arm-test.sh || status=1
  # What ran must be what the programs list: a part that fell out would otherwise look like a pass.
  ran=$(cat /tmp/arm-results/* | awk "{ n += \$1 } END { print n + 0 }")
  listed=$(awk "{ n += \$2 } END { print n + 0 }" "$parts.cases")
  echo "ARM suite, part $PART of $PARTS: $ran of $listed test cases ran here"
  [ "$PARTS" != 1 ] || [ "$ran" = "$listed" ] || { echo "Some test cases did not run"; status=1; }
  [ "$PART" = 1 ] || exit $status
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
