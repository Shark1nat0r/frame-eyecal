#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
# shellcheck source=tools/fetch-pinned.sh
. tools/fetch-pinned.sh
OPENVR=v2.18.4
sdk=build/sdk
mkdir -p "$sdk"
for f in headers/openvr.h:8a60c7fca0541b5819da9b0ecdbaec9cb99a471887b652b62f034b96746b5fa9 \
    bin/linuxarm64/libopenvr_api.so:1923cb03f55c64cb2fda593c0e2fd8dd48d78d4959f5b7063c8ec350e3d57962 \
    LICENSE:f56ff606104d4ef18e617921a75c73ad73b5a1a1d70c69590c29de16919e04ad; do
    path=${f%%:*}
    fetch_pinned "https://raw.githubusercontent.com/ValveSoftware/openvr/$OPENVR/$path" "$sdk/$(basename "$path")" "${f##*:}"
done
