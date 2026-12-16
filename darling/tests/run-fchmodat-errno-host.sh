#!/bin/bash
# Usage: darling/tests/run-fchmodat-errno-host.sh [source-root]
# Run this same fixture against another checkout for a before/after comparison.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:-$here/../..}" && pwd)
emu=$root/darling/src/libsystem_kernel/emulation
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
[ "$(uname -s):$(uname -m)" = Linux:x86_64 ] || {
	echo "fchmodat-errno: requires Linux x86_64" >&2; exit 2;
}
mkdir -p "$work/inc/darling" "$work/inc/sys" "$work/inc/os"
ln -s "$emu/include" "$work/inc/darling/emulation"
ln -s "$root/bsd/sys/errno.h" "$work/inc/sys/errno.h"
# The unused lkm.h declarations include this guest-only header.
: > "$work/inc/os/tsd.h"
"${CC:-cc}" -std=gnu11 ${CFLAGS:--O2 -g} -Wall -Wextra -Werror -Wstrict-prototypes \
	-D__DARWIN_UNIX03=1 -D__DARWIN_C_LEVEL=900000L -I"$work/inc" \
	"$emu/src/xnu_syscall/bsd/impl/unistd/fchmodat.c" \
	"$emu/src/conversion/errno.c" "$here/fchmodat-errno-host.c" -o "$work/test"
"$work/test"
