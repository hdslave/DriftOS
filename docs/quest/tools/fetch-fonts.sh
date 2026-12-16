#!/usr/bin/env bash
# Fetch the three open-licensed font families the pictures' lettering is outlined from (SIL OFL 1.1) into tools/.fonts/.
# The fonts are not committed: the SVGs carry outlines, and the web page loads its fonts from Google Fonts.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
dest="$here/.fonts"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$dest"
cd "$tmp"

fetch() { # <npm package> <version> <font file>...
    local pkg="$1" version="$2"
    shift 2
    tar -xzf "$(npm pack --silent "@fontsource/$pkg@$version")"
    for file in "$@"; do
        cp "package/files/$file" "$dest/"
    done
    cp package/LICENSE "$dest/$pkg-LICENSE.txt"
    rm -rf package
}

fetch michroma 5.3.1 michroma-latin-400-normal.woff
fetch titillium-web 5.3.1 titillium-web-latin-400-normal.woff titillium-web-latin-600-normal.woff
fetch dm-serif-display 5.3.1 dm-serif-display-latin-400-italic.woff
ls "$dest"
