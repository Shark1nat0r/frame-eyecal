#!/bin/sh
# Installs pinned lint tools into build/lint-tools (semgrep requires Python 3.10-3.14).
set -eu
cd "$(dirname "$0")/.."
SHFMT=v3.15.0 # not on PyPI; checked by tools/check-updates.sh
SHFMT_SHA256_AMD64=f2492d84c0608cccadabf7b1f94f0b669352f17c5d19ecac5f1418b6835f5e41
SHFMT_SHA256_ARM64=80d76b688845a088c186a33842ab92678de473535e8c4a52a8777d0c69bd435a
dir=build/lint-tools

py=
for v in 3.14 3.13 3.12 3.11 3.10; do
    if command -v "python$v" >/dev/null; then
        py=python$v
        break
    fi
done
[ -n "$py" ] || {
    echo "lint-deps: needs Python 3.10 to 3.14 (Fedora 45: sudo dnf install python3.14)" >&2
    exit 1
}
rm -rf "$dir"
"$py" -m venv "$dir"
"$dir/bin/pip" install -q --disable-pip-version-check -r requirements-lint.txt

case $(uname -m) in
x86_64) arch=amd64 sum=$SHFMT_SHA256_AMD64 ;;
aarch64) arch=arm64 sum=$SHFMT_SHA256_ARM64 ;;
*)
    echo "lint-deps: no shfmt for $(uname -m)" >&2
    exit 1
    ;;
esac
# shellcheck source=tools/fetch-pinned.sh
. tools/fetch-pinned.sh
fetch_pinned "https://github.com/mvdan/sh/releases/download/$SHFMT/shfmt_${SHFMT}_linux_$arch" "$dir/bin/shfmt" "$sum"
chmod +x "$dir/bin/shfmt"
echo "lint-deps: tools installed in $dir"
