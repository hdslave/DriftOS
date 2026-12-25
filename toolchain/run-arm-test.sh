#!/bin/sh
# One ARM test program under qemu-arm, in the toolchain container: scripts/armel-check.sh runs several at a time. Prints
# its result in one piece, and all of its output when it fails.
set -u
program=$1
out=$(mktemp)
trap 'rm -f "$out"' EXIT
start=$(date +%s)
status=1
if sh "$(dirname "$0")/check-glibc.sh" "$program" >"$out" 2>&1 &&
    qemu-arm -L /opt/sp16/sysroot "$program" >"$out" 2>&1; then
    result=$(grep -E "^(All tests passed|test cases:)" "$out") && status=0
fi
exec 9>/tmp/arm-tests.lock
flock 9
if [ "$status" = 0 ]; then
    printf '%-48s %s, %s s\n' "$program" "$result" "$(($(date +%s) - start))"
else
    printf '%-48s FAILED\n' "$program"
    cat "$out"
fi
exit "$status"
