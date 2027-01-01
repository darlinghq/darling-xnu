#!/bin/bash
# Usage: darling/tests/run-vchroot-proc-magic-link.sh [source-root]
#
# Builds darling/tests/vchroot-proc-magic-link.c against vchroot_userspace.c of <source-root> (default: this checkout)
# and runs it on the host. No Darling build and no darlingserver are needed. Pass a checkout or a `git archive` of an
# earlier revision to see the test fail without the fix.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:-$here/../..}" && pwd)
emu=$root/darling/src/libsystem_kernel/emulation
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# the source includes <darling/emulation/...>
mkdir -p "$work/inc/darling" "$work/t/tests"
ln -s "$emu/include" "$work/inc/darling/emulation"
# the test includes the source relative to itself; put it where the revision under test keeps the source
ln -s "$root/darling/src" "$work/t/src"
cp "$here/vchroot-proc-magic-link.c" "$work/t/tests/"

${CC:-cc} -std=gnu11 -O1 -g -Wall -Wno-unused-function -I"$work/inc" \
	-o "$work/t/test" "$work/t/tests/vchroot-proc-magic-link.c"
TMPDIR=$work "$work/t/test"
