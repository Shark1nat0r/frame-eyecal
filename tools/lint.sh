#!/bin/bash
set -uo pipefail
cd "$(dirname "$0")/.." || exit 1
if [ -x build/lint-tools/bin/semgrep ]; then
    PATH="$PWD/build/lint-tools/bin:$PATH"
else
    echo "lint: note: build/lint-tools is missing, using tools from PATH, whose versions can differ from CI." >&2
    echo "lint: install the pinned ones with tools/lint-deps.sh" >&2
fi

missing=()
for t in clang-format clang-tidy shfmt shellcheck hadolint semgrep g++; do command -v "$t" >/dev/null || missing+=("$t"); done
if ((${#missing[@]})); then
    echo "lint: missing ${missing[*]}; see the top of tools/lint.sh" >&2
    exit 1
fi

failed=()
step() {
    local name=$1
    shift
    echo "== $name"
    "$@" || failed+=("$name")
}

mapfile -t shell_files < <(git ls-files '*.sh' .githooks)
mapfile -t cpp_files < <(git ls-files '*.cpp' '*.h' '*.c') # shim/*.c and its tests too
if [ "${1:-}" = --fix ]; then
    clang-format -i "${cpp_files[@]}"
    shfmt -w "${shell_files[@]}"
fi

step clang-format clang-format --dry-run --Werror "${cpp_files[@]}"
step shfmt shfmt -d "${shell_files[@]}"
step shellcheck shellcheck -x "${shell_files[@]}"
step hadolint hadolint Containerfile

run_clang_tidy() {
    tools/openvr-sdk.sh && tools/nlohmann-json.sh || return 1
    git ls-files 'src/*.cpp' 'tests/*.cpp' | xargs -P "$(nproc)" -n 1 clang-tidy --quiet 2>/dev/null
}
step clang-tidy run_clang_tidy

# semgrep-core needs unlimited stack to avoid SIGSEGV; mutable-tag excluded because GitHub actions use major tags.
run_semgrep() (
    ulimit -s unlimited
    semgrep scan --metrics=off --error --quiet \
        --config .semgrep.yml --config p/default --config p/trailofbits --config p/cwe-top-25 \
        --config p/github-actions --config p/dockerfile --config p/secrets \
        --exclude-rule yaml.github-actions.security.github-actions-mutable-action-tag.github-actions-mutable-action-tag
)
# The test build runs beside semgrep; its output is printed after.
tests_log=$(mktemp)
tests/run.sh >"$tests_log" 2>&1 &
tests_pid=$!
step semgrep run_semgrep
echo "== tests"
wait "$tests_pid" || failed+=(tests)
cat "$tests_log"
rm -f "$tests_log"

if ((${#failed[@]})); then
    echo "lint: FAILED: ${failed[*]}" >&2
    exit 1
fi
echo "lint: all checks passed"
