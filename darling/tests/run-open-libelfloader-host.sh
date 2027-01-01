#!/bin/bash
# Usage: darling/tests/run-open-libelfloader-host.sh [source-root]
# Builds for-libelfloader.c of <source-root> (default: this checkout) for the host and runs
# darling/tests/open-libelfloader-host.c against it.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:-$here/../..}" && pwd)
emu=$root/darling/src/libsystem_kernel/emulation
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
arch=
[ "$(uname -m)" != aarch64 ] || arch=-D__arm64__

mkdir -p "$work/inc/darling" "$work/guest/darling/emulation/common/bsdthread" "$work/guest/sys"
ln -s "$emu/include" "$work/inc/darling/emulation"
# the per-thread working directory needs guest pthread headers
echo 'int get_perthread_wd(void);' > "$work/guest/darling/emulation/common/bsdthread/per_thread_wd.h"
ln -s "$root/bsd/sys/errno.h" "$work/guest/sys/errno.h"

flags="-std=gnu11 -O1 -g -Wall $arch"
objects=
for source in linux_premigration/ext/for-libelfloader.c conversion/fcntl/open.c conversion/errno.c; do
	object=$work/$(basename "$source" .c).o
	${CC:-cc} $flags -D__DARWIN_UNIX03=1 -D__DARWIN_C_LEVEL=900000L -I"$work/guest" -I"$work/inc" \
		-c "$emu/src/$source" -o "$object"
	objects="$objects $object"
done
${CC:-cc} $flags -D_GNU_SOURCE -o "$work/test" "$here/open-libelfloader-host.c" $objects
TMPDIR=${TMPDIR:-$work} "$work/test"
