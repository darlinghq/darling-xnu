#!/bin/bash
# Usage: darling/tests/run-vchroot-icase-index.sh [source-root]
#
# Builds darling/tests/vchroot-icase-index.c against vchroot_userspace.c of <source-root> (default: this checkout) and
# runs it on the host, once with the default index arena and once with one too small for the test's directories. No
# Darling build and no darlingserver are needed. Pass a checkout or a `git archive` of an earlier revision to see the
# test fail without the directory index.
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
cp "$here/vchroot-icase-index.c" "$work/t/tests/"

for arena in "" "-DICASE_ARENA_BYTES=65536"; do
	${CC:-cc} -std=gnu11 -O1 -g -Wall -Wno-unused-function -DTEST -I"$work/inc" -I"$emu/src/linux_premigration" $arena \
		-o "$work/t/test" "$work/t/tests/vchroot-icase-index.c" "$emu/src/linux_premigration/name_equivalence.c"
	"$work/t/test"
done
