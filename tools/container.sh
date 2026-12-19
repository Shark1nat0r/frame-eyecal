# shellcheck shell=bash
# Helpers for running in the build image, which cross-compiles for arm64 (sourced by build.sh and preview.sh from the repo root).

need_arm64() {
    [ "$(uname -m)" = aarch64 ] || [ -e /proc/sys/fs/binfmt_misc/qemu-aarch64 ] || {
        echo "register qemu-aarch64 binfmt first" >&2
        exit 1
    }
}

# The image runs on this machine's own architecture. Always passed to podman: without it a cached base image of another
# architecture is used silently.
host_arch() { podman info --format '{{.Host.Arch}}'; }

# in_build_image [PODMAN_OPTION...] -- COMMAND...
# Runs COMMAND in frame-eyecal-build with the repo at /src. Rootless podman: files it writes belong to the user.
in_build_image() {
    local opts=()
    while [ "$1" != -- ]; do
        opts+=("$1")
        shift
    done
    shift
    podman run --rm --arch "$(host_arch)" -v "$PWD":/src:Z -w /src "${opts[@]}" frame-eyecal-build "$@"
}
