#!/bin/bash
# Usage: darling/tests/run-open-strict-host.sh [source-root]
# Builds the production handlers for the host and runs darling/tests/open-strict-host.c against them. No Darling build
# and no darlingserver are needed. Run as an ordinary user (root skips the permission checks).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:-$here/../..}" && pwd)
emu=$root/darling/src/libsystem_kernel/emulation
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cc=${CC:-cc}
arch=
[ "$(uname -m)" != aarch64 ] || arch=-D__arm64__

mkdir -p "$work/inc/darling" "$work/inc/darlingserver" "$work/inc/os" "$work/guest/sys"
ln -s "$emu/include" "$work/inc/darling/emulation"
# the per-thread working directory needs guest pthread headers
mkdir -p "$work/guest/darling/emulation/common/bsdthread"
echo 'int get_perthread_wd(void);' > "$work/guest/darling/emulation/common/bsdthread/per_thread_wd.h"
: > "$work/inc/os/tsd.h"
echo 'int dserver_rpc_console_open(int* out_console);' > "$work/inc/darlingserver/rpc.h"
ln -s "$root/bsd/sys/errno.h" "$work/guest/sys/errno.h"
# the Darwin values openat.c takes from <sys/fcntl.h>
cat > "$work/guest/sys/fcntl.h" <<'HDR'
#define O_RDONLY 0
#define O_ACCMODE 3
#define O_CREAT 0x200
#define O_TRUNC 0x400
#define O_DP_AUTHENTICATE 4
#define AUTH_OPEN_NOAUTHFD -1
HDR

# the test includes the path lookup relative to itself: put it where the revision under test keeps the source
mkdir -p "$work/t/tests"
ln -s "$root/darling/src" "$work/t/src"
cp "$here/open-strict-host.c" "$work/t/tests/"

flags="-std=gnu11 -O1 -g -Wall -Wno-unused-function $arch"
objects=
for source in xnu_syscall/bsd/impl/fcntl/openat.c xnu_syscall/bsd/impl/unistd/faccessat.c \
	xnu_syscall/bsd/impl/unistd/fchmodat.c xnu_syscall/bsd/impl/unistd/unlinkat.c \
	xnu_syscall/bsd/impl/unistd/linkat.c \
	xnu_syscall/bsd/helper/misc/common_at.c conversion/fcntl/open.c conversion/errno.c; do
	object=$work/$(basename "$source" .c).o
	$cc $flags -D__DARWIN_UNIX03=1 -D__DARWIN_C_LEVEL=900000L -I"$work/guest" -I"$work/inc" -c "$emu/src/$source" -o "$object"
	objects="$objects $object"
done
$cc $flags -I"$work/inc" -c "$work/t/tests/open-strict-host.c" -o "$work/test.o"
$cc $flags -o "$work/test" "$work/test.o" $objects
TMPDIR=${TMPDIR:-$work} "$work/test"
