#!/usr/bin/env bash
# Checks that the Quest page's GENERATE panel (the Gen engine between the GEN-ENGINE markers in docs/quest/index.html)
# decides every step as DriftOS's C++ does (src/engine/seq/Generative.h): hit, play, bare, velocity, burst, ratchet,
# FREE offset and swing source, and each Woggle sample. Run it after changing either side. Needs a C++20 compiler and
# Node 18 or later. Usage: docs/quest/tools/gen-port/check.sh [cases per run, default 10000]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../../.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cases="${1:-10000}"
"${CXX:-c++}" -std=c++20 -O2 -I"$root/src" "$here/ref.cpp" -o "$work/ref"
status=0
for salt in 1 2 3 4; do
  "$work/ref" "$cases" 48 "$salt" > "$work/c$salt.jsonl"
  node "$here/cmp.js" "$root/docs/quest/index.html" "$work/c$salt.jsonl" || status=1
done
# The panel itself: GENERATE on, one 16-step bar, straight sixteenths, SEED 1-16, four bars from PLAY.
"$work/ref" "$cases" 64 9 panel > "$work/panel.jsonl"
node "$here/cmp.js" "$root/docs/quest/index.html" "$work/panel.jsonl" || status=1
exit $status
