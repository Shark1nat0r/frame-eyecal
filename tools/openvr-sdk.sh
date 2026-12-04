#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
# shellcheck source=tools/fetch-pinned.sh
. tools/fetch-pinned.sh
OPENVR=v2.15.6
sdk=build/sdk
mkdir -p "$sdk"
for f in headers/openvr.h:1e6ed57199896cc1f7c5484e50fa18955e97be15be690beb28d998c877ead7fd \
    bin/linuxarm64/libopenvr_api.so:cc3671d24dd23fb61494e8a8327cf4fe7f638a60508ff7225984a03f2f5947e9 \
    LICENSE:f56ff606104d4ef18e617921a75c73ad73b5a1a1d70c69590c29de16919e04ad; do
    path=${f%%:*}
    fetch_pinned "https://raw.githubusercontent.com/ValveSoftware/openvr/$OPENVR/$path" "$sdk/$(basename "$path")" "${f##*:}"
done
