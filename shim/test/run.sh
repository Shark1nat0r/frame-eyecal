#!/bin/sh
# Arm64 shim tests (requires arm64 for gate hook patching; set GEO_DATA for v3_test).
# The C tests run under ASan and UBSan; SAN= (empty) runs them without (e.g. where ASan cannot map its shadow).
set -eu
cd "$(dirname "$0")/.."
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
SAN=${SAN-"-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"}
# Leak checks off: the shim keeps some allocations for the process lifetime, and LSan cannot run under qemu-user
export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0}"
# A library constructor that unlocks a mutex before the shim's own constructor ran (constructor order)
printf '%s\n' '#include <pthread.h>' 'static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;' \
    '__attribute__((constructor)) static void early(void) { pthread_mutex_lock(&mu); pthread_mutex_unlock(&mu); }' >"$t/early.c"
# The compiles are independent and run in parallel (slow under qemu); the tests run one at a time below, since
# they share /dev/shm.
cc=${CC:-gcc}
CT="-std=gnu11 -O2 -Wall -Wextra -Wshadow -Wno-unused-function"
pids=""
build() {
    "$@" &
    pids="$pids $!"
}
build "$cc" -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-function -fPIC -shared -DFRAME_EYECAL_SHIM_TEST -o "$t/shim_test.so" frame_eyecal_shim.c -lm -ldl -lpthread
build "$cc" -std=gnu11 -O2 -Wall -o "$t/harness" test/harness.c -lm
build_early() {
    "$cc" -fPIC -shared -o "$t/libearly.so" "$t/early.c" -lpthread &&
        "$cc" -std=gnu11 -O2 -Wall -o "$t/harness_early" test/harness.c -Wl,--no-as-needed "$t/libearly.so" -Wl,-rpath,"$t" -lm
}
build build_early
# shellcheck disable=SC2086 # CT and SAN are flag lists
build "$cc" $CT $SAN -o "$t/gate_test" test/gate_test.c -lm -ldl
# shellcheck disable=SC2086
build "$cc" $CT $SAN -o "$t/unit_test" test/unit_test.c -lm -ldl -lpthread
# shellcheck disable=SC2086
build "$cc" $CT $SAN -o "$t/rc_test" test/rc_test.c -lm -ldl -lpthread
v3=0
if [ -n "${GEO_DATA:-}" ] && [ -f "$GEO_DATA/pairs.bin" ]; then
    v3=1
    # shellcheck disable=SC2086
    build "$cc" $CT $SAN -o "$t/v3_test" test/v3_test.c -lm -ldl -lpthread
fi
for p in $pids; do wait "$p" || {
    echo "shim tests: a compile failed" >&2
    exit 1
}; done
fails=0
expect() {
    if printf '%s\n' "$3" | grep -q -E -- "$2"; then echo "PASS: $1"; else
        echo "FAIL: $1 (wanted /$2/)"
        printf '%s\n' "$3" | sed 's/^/    /'
        fails=$((fails + 1))
    fi
}
# Cross builds can run the tests without a system-wide binfmt registration.
# Pass the guest preload to QEMU so the host loader never tries to load it.
run_arm() {
    if [ -n "${QEMU_AARCH64:-}" ]; then
        "$QEMU_AARCH64" "$@"
    else
        "$@"
    fi
}
run() {
    lib=${1:-$t/shim_test.so}
    harness=${2:-$t/harness}
    if [ -n "${QEMU_AARCH64:-}" ]; then
        FRAME_EYECAL_CONF="$t/c.conf" run_arm -E "LD_PRELOAD=$lib" "$harness" 2>&1
    else
        LD_PRELOAD="$lib" FRAME_EYECAL_CONF="$t/c.conf" "$harness" 2>&1
    fi
}

base=$(run_arm "$t/harness" 2>&1 | grep '^after publish' | sed 's/[|+.]/\\&/g')
rm -f /dev/shm/frame-eyecal-shim
out=$(run ../build/frame_eyecal_shim.so)
expect "production shim on an unknown build stays passive" "unknown build, passive" "$out"
expect "  and writes no status file (only the tracker itself does)" "^none$" "$([ -e /dev/shm/frame-eyecal-shim ] && echo exists || echo none)"
expect "  and leaves the record alone" "$base" "$out"

printf "id none\n" >"$t/c.conf"
out=$(run)
expect "no geo line: Valve's output unchanged" "$base" "$out"
expect "nothing outside the gaze fields changed" "outside the gaze fields: 0" "$out"
printf "id test-v3\ngeo 2\ngeoconf %s\neuro 1 0.6 1\n" "$PWD/test/model_sample.conf" >"$t/c.conf"
out=$(run)
expect "geo 2 with a model conf but without the per-frame hook: off, Valve's output" "gate is not hooked" "$out"
expect "  conf id read" "id 'test-v3'" "$out"
expect "  record unchanged" "$base" "$out"
printf "euro 50 0.6\n" >"$t/c.conf"
expect "euro out of range: refused" "euro line refused" "$(run)"
printf "dist 1 0.9 0.25 20 0.15 2\n" >"$t/c.conf"
expect "dist with too many values: refused" "line refused" "$(run)"
printf "blink 0.45 0.05 0.5 0.045 0.9\n" >"$t/c.conf"
expect "blink short_s > max_s: refused" "line refused" "$(run)"
printf "geo 2 7.2 0.2 0.02 6 2 1\n" >"$t/c.conf"
expect "geo with too many values: refused" "geo line refused" "$(run)"
printf "geo 2\n" >"$t/c.conf"
expect "geo without geoconf: off" "geo mode 0" "$(run)"
rm -f "$t/c.conf"
expect "no conf: Valve's output" "$base" "$(run)"
printf "id early\n" >"$t/c.conf"
out=$(run "$t/shim_test.so" "$t/harness_early")
expect "an unlock in another library's constructor (before the shim's): shim still verified" "eyetracking build verified" "$out"
expect "  and its conf loaded" "id 'early'" "$out"

run_arm "$t/gate_test" || fails=$((fails + 1))
run_arm "$t/unit_test" test/model_sample.conf || fails=$((fails + 1))
run_arm "$t/rc_test" test/model_sample.conf || fails=$((fails + 1))
# Optional recorded-frame test (requires $GEO_DATA/pairs.bin and model confs)
if [ "$v3" = 1 ]; then
    truncate -s 16M "$t/buf"
    # Older recorded confs may carry `weq 1`: equal eye weights, the shim's only behaviour, so the shim's
    # parser no longer knows the key. Test copies without it; the files in $GEO_DATA stay as they are.
    for f in model sh both live36 burst; do
        sed '/^weq /d' "$GEO_DATA/$f.conf" >"$t/$f.conf" || fails=$((fails + 1))
    done
    EYECAM_BUF="$t/buf" run_arm "$t/v3_test" "$GEO_DATA/pairs.bin" "$t/model.conf" "$t/sh.conf" "$t/both.conf" \
        "$t/live36.conf" "$t/burst.conf" || fails=$((fails + 1))
else
    echo "SKIP: v3_test (recorded eye frames: set GEO_DATA)"
fi
rm -f /dev/shm/frame-eyecal-shim
[ "$fails" = 0 ] || {
    echo "shim tests: $fails FAILED" >&2
    exit 1
}
echo "shim tests passed"
