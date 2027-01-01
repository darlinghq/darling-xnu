#!/bin/bash
# Usage: darling/tests/run-close-kqueue-host.sh [source-root]
# Run this same fixture against another checkout for a before/after comparison.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:-$here/../..}" && pwd)
emu=$root/darling/src/libsystem_kernel/emulation
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
arch=
case "$(uname -s):$(uname -m)" in
	Linux:x86_64) ;;
	# the emulation headers know this processor by Darwin's name
	Linux:aarch64) arch=-D__arm64__ ;;
	*) echo "close-kqueue: requires Linux x86_64 or aarch64" >&2; exit 2 ;;
esac
mkdir -p "$work/inc/darling" "$work/inc/os"
ln -s "$emu/include" "$work/inc/darling/emulation"
# The unused lkm.h declarations include this guest-only header.
: > "$work/inc/os/tsd.h"
"${CC:-cc}" -std=gnu11 ${CFLAGS:--O2 -g} -Wall -Wextra -Werror $arch -I"$work/inc" \
	"$emu/src/xnu_syscall/bsd/impl/unistd/close.c" "$here/close-kqueue-host.c" -o "$work/test"
"$work/test"
