#!/bin/sh
# Test cases of one ARM test program under qemu-arm, in the toolchain container: scripts/armel-check.sh runs several of
# these at a time. Prints the result in one piece, and all of the output when a case fails.
#
#   run-arm-test.sh PROGRAM TAGS PARTS PART    part PART (from 0) of PARTS of the cases with TAGS
#
# Leaves the number of test cases that ran in /tmp/arm-results.
set -u
program=$1 tags=$2 parts=$3 part=$4
out=$(mktemp)
trap 'rm -f "$out"' EXIT
start=$(date +%s)
status=0
qemu-arm -L /opt/sp16/sysroot "$program" "$tags" --shard-count "$parts" --shard-index "$part" >"$out" 2>&1 || status=$?
# The last such line: a test's child process can print one of its own.
result=$(grep -E "^(All tests passed|test cases:)" "$out" | tail -n 1)
case "$status $result" in
    "4 test cases:"*skipped*) status=0 ;; # every case of the part skipped itself
    "0 ") status=1 ;;                     # it ended without a result
esac
name="$(basename "$program") $tags $((part + 1))/$parts"
exec 9>/tmp/arm-tests.lock
flock 9
if [ "$status" = 0 ]; then
    echo "$result" | sed -E 's/.* in ([0-9]+) test cases?.*/\1/; s/^test cases: *([0-9]+).*/\1/' \
        >"/tmp/arm-results/$(basename "$program") $tags $part"
    printf '%-40s %s, %s s\n' "$name" "$result" "$(($(date +%s) - start))"
else
    printf '%-40s FAILED\n' "$name"
    cat "$out"
fi
[ "$status" = 0 ]
