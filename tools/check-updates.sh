#!/bin/bash
# Exit codes: 0 = current, 1 = updates available, 2 = check failed. --shipped checks release deps only.
# Ubuntu 24.04 is intentionally unpinned here (SteamOS requires glibc <= 2.39).
set -uo pipefail
cd "$(dirname "$0")/.." || exit 2

status=0
latest_tag() {
    git ls-remote --tags --refs "https://github.com/$1" 2>/dev/null | sed 's|.*refs/tags/||' | grep -E "$2" | sort -V | tail -n 1
}
# Latest published release, not the newest tag: Valve tags SDK versions before releasing them.
latest_release() {
    curl -fsSI "https://github.com/$1/releases/latest" 2>/dev/null | tr -d '\r' |
        sed -n 's|^[Ll]ocation: .*/releases/tag/||p' | grep -E "$2"
}
check_pin() {
    local want
    want=$(latest_release "$2" '^v[0-9]+\.[0-9]+\.[0-9]+$')
    if [ -z "$want" ]; then
        echo "check-updates: could not reach github.com for $2" >&2
        status=2
    elif [ "$want" != "$3" ]; then
        echo "update: $1 $3 -> $want ($4)"
        [ "$status" = 2 ] || status=1
    fi
}

check_pin "OpenVR SDK" ValveSoftware/openvr "$(sed -n 's/^OPENVR=//p' tools/openvr-sdk.sh)" \
    "set OPENVR and the three SHA-256 sums in tools/openvr-sdk.sh"
check_pin nlohmann/json nlohmann/json "$(sed -n 's/^JSON=//p' tools/nlohmann-json.sh)" \
    "set JSON and the two SHA-256 sums in tools/nlohmann-json.sh"

[ "${1:-}" = --shipped ] && {
    [ "$status" = 0 ] && echo "check-updates: OpenVR SDK and nlohmann/json are current"
    exit "$status"
}

check_pin shfmt mvdan/sh "$(sed -n 's/^SHFMT=\(v[0-9.]*\).*/\1/p' tools/lint-deps.sh)" \
    "SHFMT and both SHA-256 sums in tools/lint-deps.sh"

while read -r action major; do
    want=$(latest_tag "$action" '^v[0-9]+$')
    if [ -z "$want" ]; then
        echo "check-updates: could not look up $action" >&2
        status=2
    elif [ "${want#v}" -gt "${major#v}" ]; then
        echo "update: $action $major -> $want (.github/workflows)"
        [ "$status" = 2 ] || status=1
    fi
done < <(grep -ho 'uses: *[A-Za-z0-9_.-]*/[A-Za-z0-9_.-]*@v[0-9]*$' .github/workflows/*.yml | sed 's/uses: *//; s/@/ /' | sort -u)

[ "$status" = 0 ] && echo "check-updates: dependencies are current"
exit "$status"
