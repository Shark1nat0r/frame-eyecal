#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
# shellcheck source=tools/container.sh
. tools/container.sh
need_arm64
podman build -q --arch "$(host_arch)" -t frame-eyecal-build -f Containerfile . >/dev/null
in_build_image -- ./compile.sh
file build/frame-eyecal
