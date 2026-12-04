#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
# shellcheck source=tools/fetch-pinned.sh
. tools/fetch-pinned.sh
JSON=v3.12.0
dir=build/json
mkdir -p "$dir/nlohmann"
for f in single_include/nlohmann/json.hpp:nlohmann/json.hpp:aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63 \
    LICENSE.MIT:LICENSE:46a65cffd1ea955132d95a8dd921640714a8d6b537d2e4e482d31145ae95b603; do
    path=${f%%:*} rest=${f#*:}
    fetch_pinned "https://raw.githubusercontent.com/nlohmann/json/$JSON/$path" "$dir/${rest%%:*}" "${rest#*:}"
done
