#!/bin/bash
# Usage: darling/tests/run-tsd-base-slot.sh [--bench] [source-root]
#
# Builds darling/tests/tsd-base-slot.c against tls.c of <source-root> (default: this checkout) and runs it on an arm64
# Linux host. No Darling build and no darlingserver are needed. Pass a checkout or a `git archive` of an earlier
# revision to run the same test against it. --bench prints the cost of a call instead of testing.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
mode=
[ "${1:-}" = "--bench" ] && { mode=--bench; shift; }
root=$(cd "${1:-$here/../..}" && pwd)
emu=$root/darling/src/libsystem_kernel/emulation
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
[ "$(uname -m)" = aarch64 ] || { echo "tsd-base-slot: needs an arm64 host" >&2; exit 2; }

# the source includes <darling/emulation/...> and tests for __arm64__, which only a Darwin target defines
mkdir -p "$work/inc/darling" "$work/t/tests"
ln -s "$emu/include" "$work/inc/darling/emulation"
ln -s "$root/darling/src" "$work/t/src"
cp "$here/tsd-base-slot.c" "$work/t/tests/"

${CC:-clang} -std=gnu11 -O2 -g -Wall -Wno-unused-function -D__arm64__ -I"$work/inc" \
	-o "$work/t/test" "$work/t/tests/tsd-base-slot.c" -lpthread
"$work/t/test" ${mode:+"$mode"}
