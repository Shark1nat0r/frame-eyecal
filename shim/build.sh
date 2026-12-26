#!/bin/sh
# Build arm64 shim (glibc <= 2.39)
set -eu
cd "$(dirname "$0")/.."
mkdir -p build
"${CC:-gcc}" -std=gnu11 -O3 -mcpu=cortex-a510 -Wall -Wextra -Werror -fPIC -shared -o build/frame_eyecal_shim.so shim/frame_eyecal_shim.c -lm -ldl -lpthread
