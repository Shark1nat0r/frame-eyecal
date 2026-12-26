#!/bin/sh
# Must compile on arm64 Linux with glibc <= 2.39 (SteamOS compatibility).
set -eu
cd "$(dirname "$0")"
tools/openvr-sdk.sh
tools/nlohmann-json.sh
sdk=build/sdk
# SteamVR ships libopenxr_loader.so (no .so.1); link against a copy with that soname.
install -m 755 "${OPENXR_LOADER:-/usr/lib/aarch64-linux-gnu/libopenxr_loader.so.1}" "$sdk/libopenxr_loader.so"
patchelf --set-soname libopenxr_loader.so "$sdk/libopenxr_loader.so"
shim/build.sh &
shim_build=$!
tools/compile-par.sh build/obj src/*.cpp -- -std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -I"$sdk" \
    -isystem build/json -I/usr/include/freetype2
"${CXX:-g++}" -o build/frame-eyecal build/obj/*.o -L"$sdk" -l:libopenvr_api.so -l:libopenxr_loader.so -lvulkan -lfreetype \
    -lpng16 -lpthread -Wl,-rpath,/opt/steamvr/bin/linuxarm64
wait "$shim_build"
shim/test/run.sh
