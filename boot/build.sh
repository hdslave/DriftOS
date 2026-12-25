#!/bin/sh
# Builds the launcher's program.
#   boot/build.sh host OUT      for this PC, with pictures instead of a display (the tests)
#   boot/build.sh unit OUT      for the SP-16, inside DriftOS's toolchain image, or with $CC and $SYSROOT set
#   boot/build.sh iso OUT PROGRAM    the image to encrypt with boot/encrypt.py (needs xorriso)
#   boot/build.sh id            twelve characters that change when the launcher does
set -e
here=$(cd "$(dirname "$0")" && pwd)
what=${1:-} out=${2:-}
id() { (cd "$here" && cat autoexec.sh runner.sh ctl.sh build.sh src/*.[ch] src/*/*.[ch]) | { sha256sum 2>/dev/null || shasum -a 256; } | cut -c1-12; }
[ "$what" != id ] || { id; exit; }
[ -n "$out" ] || { sed -n '2,6p' "$0"; exit 2; }
mkdir -p "$(dirname "$out")"
zlib=$here/../third_party/zlib
program=${3:-}
set -- "$zlib/adler32.c" "$zlib/crc32.c" "$zlib/inffast.c" "$zlib/inflate.c" "$zlib/inftrees.c" "$zlib/uncompr.c" "$zlib/zutil.c"
flags="-std=gnu99 -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 -Wall -Wextra -Wshadow -Wno-format-truncation -Werror"
case $what in
host)
    # shellcheck disable=SC2086
    "${CC:-gcc}" -O1 -g -DBM_HOST $flags ${SANITIZE:-} -isystem "$zlib" "$here"/src/*.c "$here"/src/*/*.c "$@" -o "$out" -lm -lpthread -ldl
    ;;
unit)
    # The unit's librt has clock_gettime and needs libpthread, which the linker does not look for on its own
    cc=${CC:-arm-linux-gnueabi-gcc}
    # shellcheck disable=SC2086
    "$cc" -O2 $flags -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=softfp -fno-pie -no-pie \
        -ffunction-sections -fdata-sections -Wl,--gc-sections -static-libgcc ${SYSROOT:+--sysroot="$SYSROOT"} \
        -isystem "$zlib" "$here"/src/*.c "$here"/src/*/*.c "$@" -o "$out" -lm -lrt -lpthread -ldl
    "${STRIP:-${cc%gcc}strip}" "$out"
    ;;
iso)
    [ -f "$program" ] || { echo "boot/build.sh iso OUT PROGRAM" >&2; exit 2; }
    stage=$(mktemp -d)
    trap 'rm -r "$stage"' EXIT
    cp "$here/autoexec.sh" "$here/runner.sh" "$here/ctl.sh" "$here/README.md" "$here/../LICENSE" "$stage"
    cp "$program" "$stage/bootmenu"
    echo "launcher-id:$(id)" > "$stage/version"
    chmod 755 "$stage"/*.sh "$stage/bootmenu"; chmod 644 "$stage/version" "$stage/README.md" "$stage/LICENSE"
    # The same files make the same image
    find "$stage" -exec touch -d @1766534400 {} +
    SOURCE_DATE_EPOCH=1766534400 xorriso -as mkisofs -quiet -r -J -V AUTOEXEC -o "$out" "$stage"
    echo "$out: launcher $(cat "$stage/version"), $(wc -c < "$out") bytes"
    ;;
*) echo "boot/build.sh: host, unit, iso or id, not $what" >&2; exit 2 ;;
esac
