#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
# shellcheck source=tools/container.sh
. tools/container.sh
need_arm64
sudo podman build -q --arch arm64 -t frame-eyecal-build -f Containerfile . >/dev/null
in_build_image build -- ./compile.sh
file build/frame-eyecal
