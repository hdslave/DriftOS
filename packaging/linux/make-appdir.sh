#!/bin/sh
# Builds the AppDir of the Linux desktop build (plan §13.2 "Packaging") and, when appimagetool is on PATH, the
# AppImage from it:
#   packaging/linux/make-appdir.sh <build dir> <AppDir> [<output .AppImage>]
# Layout: usr/bin/driftos, usr/share/driftos/resources/{atlas,controllers,fonts,icons,midi-guide} (the program finds them
# from its own path, see app/Bootstrap.cpp), the .desktop file and the icon at the top and under usr/share, AppRun.
# Nothing is bundled: besides the C and C++ runtimes the program links libasound, libX11 and (with APP_LINUX_WAYLAND)
# libwayland-client + libxkbcommon, which every desktop distribution has; libjack and libdbus are loaded with dlopen.
# Build on the distribution baseline (glibc 2.31) for a release, so the C++ runtime of the oldest supported system is
# new enough.
set -eu

if [ $# -lt 2 ]; then
    echo "usage: $0 <build dir> <AppDir> [<output .AppImage>]" >&2
    exit 2
fi
build=$1
appdir=$2
here=$(cd "$(dirname "$0")" && pwd)
source=$(cd "$here/../.." && pwd)
program="$build/src/app/driftos"
if [ ! -x "$program" ]; then
    echo "$program not found: build the app first" >&2
    exit 1
fi

rm -rf "$appdir"
mkdir -p "$appdir/usr/bin" "$appdir/usr/share/driftos/resources" "$appdir/usr/share/applications" \
    "$appdir/usr/share/icons/hicolor/512x512/apps"
cp "$program" "$appdir/usr/bin/driftos"
for dir in atlas controllers film fonts icons midi-guide; do
    cp -R "$source/resources/$dir" "$appdir/usr/share/driftos/resources/"
done
cp "$here/driftos.desktop" "$appdir/usr/share/applications/driftos.desktop"
cp "$here/driftos.desktop" "$appdir/driftos.desktop"
cp "$source/resources/icons/app-icon.png" "$appdir/usr/share/icons/hicolor/512x512/apps/driftos.png"
cp "$source/resources/icons/app-icon.png" "$appdir/driftos.png"
docs=$appdir/usr/share/doc/driftos
mkdir -p "$docs"
cp "$source/LICENSE" "$source/LICENSING.md" "$source/THIRD_PARTY.md" "$docs/"
cp "$source/third_party/clap/LICENSE" "$docs/CLAP-LICENSE.txt"
cp "$source/third_party/zlib/LICENSE" "$docs/ZLIB-LICENSE.txt"
cp "$source/licenses/FDLIBM-LICENSE.txt" "$source/licenses/VMPC2000XL-LICENSE.txt" "$docs/"
cat > "$appdir/AppRun" <<'EOF'
#!/bin/sh
here=$(dirname "$(readlink -f "$0")")
exec "$here/usr/bin/driftos" "$@"
EOF
chmod +x "$appdir/AppRun"

if [ $# -ge 3 ]; then
    if command -v appimagetool >/dev/null 2>&1; then
        appimagetool "$appdir" "$3"
    else
        echo "appimagetool not on PATH: AppDir only" >&2
    fi
fi
