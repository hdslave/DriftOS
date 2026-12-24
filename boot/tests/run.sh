#!/bin/sh
# All tests of the launcher on this PC:  boot/tests/run.sh [FOLDER FOR THE BUILD]
# test_session.py needs root for a mount namespace of its own; elsewhere it is skipped, and says so.
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$(mktemp -d)}
export ASAN_OPTIONS=detect_leaks=0
export SANITIZE="-fsanitize=address,undefined"
"$here/../build.sh" host "$out/bootmenu"
"${CC:-gcc}" -std=gnu99 -Wall -I"$here/../src" "$here/test-standby-panel.c" -o "$out/test-standby-panel"
"$out/test-standby-panel"
"${CC:-gcc}" -std=gnu99 -D_GNU_SOURCE -Wall $SANITIZE "$here/test-vhs.c" -o "$out/test-vhs" -lm
"$out/test-vhs"
"$here/test-standby-runner.sh"
python3 "$here/test_updates.py" "$out/bootmenu"
python3 "$here/test_menu.py" "$out/bootmenu"
python3 "$here/test_image.py"
if [ "$(id -u)" = 0 ]; then python3 "$here/test_session.py" "$out/bootmenu"
elif sudo -n true 2>/dev/null; then sudo -E python3 "$here/test_session.py" "$out/bootmenu"
else echo "SKIPPED test_session.py: it needs root"; fi
