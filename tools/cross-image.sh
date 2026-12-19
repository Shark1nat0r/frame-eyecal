#!/bin/sh
# Sets up the Ubuntu build image: build-deps.txt with the compiler as an arm64 cross-compiler and the libraries for
# arm64. gcc, g++ and objdump then mean the arm64 ones, so the build scripts are the same as on native arm64 (CI).
# Usage: tools/cross-image.sh DEPS_FILE
set -eu
deps=$1
if [ "$(dpkg --print-architecture)" = arm64 ]; then
    apt-get update
    xargs -a "$deps" apt-get install -y --no-install-recommends
else
    # Ubuntu serves arm64 packages from a different mirror
    sed -i "/^Types:/a Architectures: $(dpkg --print-architecture)" /etc/apt/sources.list.d/ubuntu.sources
    cat >/etc/apt/sources.list.d/arm64.sources <<SOURCES
Types: deb
URIs: http://ports.ubuntu.com/ubuntu-ports/
Suites: noble noble-updates noble-security
Components: main universe
Architectures: arm64
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg
SOURCES
    dpkg --add-architecture arm64
    apt-get update
    # libasan8 and libubsan1: the shim tests run with the sanitizers
    sed -e 's/^g++$/g++-aarch64-linux-gnu/' -e 's/^lib.*/&:arm64/' "$deps" |
        xargs apt-get install -y --no-install-recommends libstdc++6:arm64 libasan8:arm64 libubsan1:arm64
    for t in gcc g++ objdump; do ln -s "/usr/bin/aarch64-linux-gnu-$t" "/usr/local/bin/$t"; done
fi
rm -rf /var/lib/apt/lists/*
