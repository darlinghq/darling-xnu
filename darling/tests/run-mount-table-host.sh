#!/bin/bash
# Usage: darling/tests/run-mount-table-host.sh [source-root [timed-lookups]]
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
	*) echo "mount-table: requires Linux x86_64 or aarch64" >&2; exit 2 ;;
esac
mkdir -p "$work/inc/darling" "$work/inc/os" "$work/inc/libsimple"
ln -s "$emu/include" "$work/inc/darling/emulation"
# The unused lkm.h declarations include this guest-only header.
: > "$work/inc/os/tsd.h"
cat > "$work/inc/libsimple/lock.h" <<'LOCK'
typedef int libsimple_lock_t;
#define LIBSIMPLE_LOCK_INITIALIZER 0
#define libsimple_lock_init(lock) ((void)(lock))
#define libsimple_lock_lock(lock) ((void)(lock))
#define libsimple_lock_unlock(lock) ((void)(lock))
LOCK
flags="-std=gnu11 ${CFLAGS:--O2 -g} -Wall -Wextra -Werror $arch -I$work/inc"
"${CC:-cc}" $flags -Dstrtok_r=counting_strtok_r -c "$emu/src/xnu_syscall/bsd/impl/stat/mount_table.c" -o "$work/table.o"
"${CC:-cc}" $flags ${LDFLAGS:-} "$here/mount-table-host.c" "$work/table.o" -o "$work/test"
"$work/test" ${2:+"$2"}
