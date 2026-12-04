# shellcheck shell=sh
fetch_pinned() {
    [ -f "$2" ] || curl -sSfL -o "$2" "$1"
    if ! echo "$3  $2" | sha256sum -c --quiet -; then
        echo "checksum mismatch for $2 ($1), removed it" >&2
        rm -f "$2"
        exit 1
    fi
}
