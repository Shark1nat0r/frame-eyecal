# shellcheck shell=bash
# Helpers for running in the arm64 build image (sourced by build.sh and preview.sh from the repo root).

need_arm64() {
    [ "$(uname -m)" = aarch64 ] || [ -e /proc/sys/fs/binfmt_misc/qemu-aarch64 ] || {
        echo "register qemu-aarch64 binfmt first" >&2
        exit 1
    }
}

# in_build_image OWNED [PODMAN_OPTION...] -- COMMAND...
# Runs COMMAND in frame-eyecal-build with the repo at /src, then gives OWNED (written as root) back to the user.
in_build_image() {
    local owned=$1 opts=()
    shift
    while [ "$1" != -- ]; do
        opts+=("$1")
        shift
    done
    shift
    local rc=0
    sudo podman run --rm --arch arm64 -v "$PWD":/src:Z -w /src "${opts[@]}" frame-eyecal-build "$@" || rc=$?
    sudo chown -R "$(id -u):$(id -g)" "$owned"
    return "$rc"
}
