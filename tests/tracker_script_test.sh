#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."

# shellcheck source=dist-files/frame-eyecal-tracker.sh
. dist-files/frame-eyecal-tracker.sh

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

mk_env() {
    local out=$1
    shift
    printf '%s\0' "$@" >"$out"
}

check_foreign() {
    local label=$1 et_env=$2 vr_env=$3 want=$4
    foreign_preloads "$et_env" "$vr_env"
    local got="$FOREIGN_LIBS:$FOREIGN_UNCERTAIN"
    if [ "$got" != "$want" ]; then
        printf 'FAIL %s: got [%s], want [%s]\n' "$label" "$got" "$want" >&2
        exit 1
    fi
}

mk_env "$tmp/plain" "HOME=/home/steamos" "PATH=/usr/bin"
mk_env "$tmp/empty_pre" "HOME=/home/steamos" "LD_PRELOAD="
mk_env "$tmp/ws_pre" "HOME=/home/steamos" $'LD_PRELOAD= : \t '
mk_env "$tmp/camtap" "HOME=/home/steamos" "LD_PRELOAD=/home/steamos/.local/share/frame-hand-tracking/lib/libfht_camtap.so"
mk_env "$tmp/other" "HOME=/home/steamos" "LD_PRELOAD=/home/steamos/other-tool/other_shim.so"
mk_env "$tmp/both_space" "HOME=/home/steamos" "LD_PRELOAD=/home/steamos/.local/share/frame-hand-tracking/lib/libfht_camtap.so /opt/other/eye_mod.so"
mk_env "$tmp/both_colon" "LD_PRELOAD=/a/one.so:/b/two.so:/c/one.so"
mk_env "$tmp/vr_colon" "HOME=/home/steamos" "LD_PRELOAD=/b/two.so /a/one.so"
mk_env "$tmp/prefix_var" "HOME=/home/steamos" "LD_PRELOAD_EXTRA=/x.so"
mk_env "$tmp/slashes" "LD_PRELOAD=/a/foo.so/ : ///"
: >"$tmp/empty_file"

# Plain and empty/whitespace LD_PRELOAD: not foreign
check_foreign plain "$tmp/plain" "$tmp/plain" ":0"
check_foreign empty_pre "$tmp/empty_pre" "$tmp/plain" ":0"
check_foreign ws_pre "$tmp/ws_pre" "$tmp/plain" ":0"

# Same service-wide LD_PRELOAD on vrserver (UmeFrame): not foreign
check_foreign shared_camtap "$tmp/camtap" "$tmp/camtap" ":0"

# Unreadable or empty vrserver environ: cautious foreign + uncertain
check_foreign missing_vr "$tmp/camtap" "" "libfht_camtap.so:1"
check_foreign empty_vr "$tmp/camtap" "$tmp/empty_file" "libfht_camtap.so:1"
check_foreign unreadable_vr "$tmp/other" "$tmp/no_such_file" "other_shim.so:1"

# Readable vrserver without LD_PRELOAD: foreign and certain
check_foreign tracker_only "$tmp/other" "$tmp/plain" "other_shim.so:0"

# Service-wide lib plus extra tracker-only lib (space-separated)
check_foreign extra_space "$tmp/both_space" "$tmp/camtap" "eye_mod.so:0"

# Colon vs space separators, order independence, and deduplicated basenames
check_foreign extra_colon "$tmp/both_colon" "$tmp/vr_colon" "one.so:0"
check_foreign dedup_names "$tmp/both_colon" "$tmp/plain" "one.so, two.so:0"

# Edge cases: prefix-similar var, trailing slashes, empty/missing tracker environ
check_foreign prefix_var "$tmp/prefix_var" "$tmp/plain" ":0"
check_foreign slashes "$tmp/slashes" "$tmp/plain" "foo.so, ///:0"
check_foreign empty_et "$tmp/empty_file" "$tmp/plain" ":0"
check_foreign missing_et "$tmp/no_such_file" "$tmp/plain" ":0"

echo "tracker_script_test: all checks passed"
