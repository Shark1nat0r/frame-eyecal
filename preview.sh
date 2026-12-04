#!/bin/bash
# Renders sample UI screens (--headset uses SteamOS fonts for README screenshots).
set -euo pipefail
cd "$(dirname "$0")"
headset=0
if [ "${1:-}" = --headset ]; then
    headset=1
    shift
fi
out=${1:-build/preview}
[ -x build/frame-eyecal ] || {
    echo "build/frame-eyecal is missing: run ./build.sh first" >&2
    exit 1
}
mkdir -p "$out"
rm -f "$out"/*.png

if ((headset)); then
    HOST=${FRAME_HOST:-frame}
    scp -q build/frame-eyecal "$HOST:/tmp/frame-eyecal-preview"
    ssh "$HOST" 'rm -rf /tmp/eyecal-preview && mkdir /tmp/eyecal-preview && EYECAL_PREVIEW=/tmp/eyecal-preview timeout 30 /tmp/frame-eyecal-preview >/dev/null 2>&1; true'
    scp -q "$HOST:/tmp/eyecal-preview/*.png" "$out/"
else
    # shellcheck source=tools/container.sh
    . tools/container.sh
    need_arm64
    command -v fc-match >/dev/null || {
        echo "fc-match (fontconfig) is missing" >&2
        exit 1
    }
    mkdir -p build/fonts
    for style in Medium Regular; do
        f=$(fc-match -f '%{file}' "Noto Sans:style=$style")
        [ "$(basename "$f")" = "NotoSans-$style.ttf" ] || {
            echo "Noto Sans $style not found (fc-match gave $f); install the Noto Sans fonts" >&2
            exit 1
        }
        cp "$f" build/fonts/
    done
    # Mount $out separately (may be outside repo); build/sdk stubs satisfy dynamic link at startup.
    abs_out=$(cd "$out" && pwd)
    in_build_image "$abs_out" -v "$PWD/build/fonts":/usr/share/fonts/noto:ro,Z -v "$abs_out":/preview:Z \
        -e EYECAL_PREVIEW=/preview -e LD_LIBRARY_PATH=/src/build/sdk \
        -- timeout 300 build/frame-eyecal >/dev/null 2>&1 || true
fi
ls "$out"/*.png
