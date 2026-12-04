#!/bin/sh
set -eu
cd "$(dirname "$0")"
d=dist/frame-eyecal
rm -rf dist && mkdir -p "$d"
cp build/frame-eyecal build/frame_eyecal_shim.so dist-files/uninstall.sh dist-files/frame-eyecal-tracker.sh \
    dist-files/frame-eyecal-tracker.service dist-files/frame-eyecal.svg LICENSE "$d/"
cp build/sdk/LICENSE "$d/LICENSE.openvr"
cp build/json/LICENSE "$d/LICENSE.nlohmann-json"
echo "${1:-dev}" >"$d/VERSION"
tar -C dist -czf dist/frame-eyecal.tar.gz frame-eyecal
(cd dist && sha256sum frame-eyecal.tar.gz >frame-eyecal.tar.gz.sha256)
