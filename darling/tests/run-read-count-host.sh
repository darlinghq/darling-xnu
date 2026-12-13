#!/bin/bash
# Usage: darling/tests/run-read-count-host.sh [source-root]
#
# Compile the actual read/pread/readlinkat handlers and dispatcher, plus the BPF
# read entry point cut out verbatim. Pass another checkout or git archive to
# run this same fixture before the fix. Requires a Linux x86_64 host.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:-$here/../..}" && pwd)
emu=$root/darling/src/libsystem_kernel/emulation
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
[ "$(uname -s):$(uname -m)" = Linux:x86_64 ] || {
	echo "read-count: requires Linux x86_64" >&2; exit 2;
}
mkdir -p "$work/inc/darling" "$work/inc/os"
ln -s "$emu/include" "$work/inc/darling/emulation"
# The unused lkm.h declarations include this guest-only header.
: > "$work/inc/os/tsd.h"

awk '
	/^int bpf_device_read\(/ { on = 1 }
	on { print }
	on && /^}/ { found = 1; exit }
	END { if (!found) exit 1 }
' "$emu/src/xnu_syscall/bsd/helper/bpf/bpf_device.c" > "$work/bpf_read.inc"

cc=${CC:-cc}
set -- -std=gnu11 ${CFLAGS:--O2 -g} -Wall -Wextra -Werror -I"$work/inc"
# The unchanged dispatcher uses an unprototyped call and a signed/sizeof comparison.
# Keep those warning allowances local to that source file.
"$cc" "$@" -Wno-strict-prototypes -Wno-sign-compare -c "$emu/src/xnu_syscall/bsd/impl/misc/syscall.c" -o "$work/dispatch.o"
"$cc" "$@" -DBPF_DEVICE_READ_INC="\"$work/bpf_read.inc\"" \
	"$emu/src/xnu_syscall/bsd/impl/unistd/read.c" \
	"$emu/src/xnu_syscall/bsd/impl/unistd/pread.c" \
	"$emu/src/xnu_syscall/bsd/impl/unistd/readlinkat.c" \
	"$here/read-count-host.c" "$work/dispatch.o" -o "$work/test"
"$work/test"
