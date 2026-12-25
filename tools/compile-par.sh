#!/bin/sh
# Compiles each source file to its own object in parallel, one g++ per core.
# Usage: tools/compile-par.sh OBJDIR SOURCE... -- G++ FLAGS...
# Objects are named after the source path (tests/main.cpp -> OBJDIR/tests_main.o); stale ones are removed first.
set -eu
objdir=$1
shift
srcs=
while [ "$#" -gt 0 ] && [ "$1" != -- ]; do
    srcs="$srcs $1"
    shift
done
[ "$#" -gt 0 ] || {
    echo "compile-par.sh: missing -- before the compiler flags" >&2
    exit 2
}
shift
mkdir -p "$objdir"
rm -f "$objdir"/*.o
# SC2086: source paths have no spaces, split on purpose; SC2016: the inner sh expands them.
# shellcheck disable=SC2086,SC2016
printf '%s\n' $srcs | xargs -P "${NIX_BUILD_CORES:-$(nproc)}" -I{} sh -c \
    'src=$1 dir=$2; shift 2; exec "${CXX:-g++}" "$@" -c -o "$dir/$(printf %s "${src%.*}" | tr / _).o" "$src"' sh {} "$objdir" "$@"
