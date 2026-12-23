#!/bin/bash
# Usage: darling/tests/run-proc-regionpath-guest-host.sh [source-root]
#
# Compiles the region path functions of proc_info.c, cut out verbatim, against the real vchroot_unexpand() and
# _readline(), and runs them on the host over made-up smaps files. An optional source root selects the tree. The test
# declares parse_smaps_firstline() with its `const char** name` parameter, so against a revision that still takes
# `char* vip_path` it does not compile: to see it fail there, restore that prototype in a copy of this script and test.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:-$here/../..}" && pwd)
emu=$root/darling/src/libsystem_kernel/emulation
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

mkdir -p "$work/inc/darling"
ln -s "$emu/include" "$work/inc/darling/emulation"

awk '
	/^static long _proc_pidinfo_regionpath_setup\(/ { on = 1 }
	/^\/\/ enum vtype / { found = on; exit }
	on { print }
	END { if (!found) { print "cannot cut the region functions out of proc_info.c" > "/dev/stderr"; exit 1 } }
' "$emu/src/xnu_syscall/bsd/impl/misc/proc_info.c" > "$work/region.inc"

cc=${CC:-cc}
set -- -std=gnu11 -O1 -g -Wall -I"$work/inc"
"$cc" "$@" -Wno-unused-function -DTEST -Dmain=vchroot_cli_main -DLINUX_AT_SYMLINK_NOFOLLOW=AT_SYMLINK_NOFOLLOW \
	-c "$emu/src/linux_premigration/vchroot_userspace.c" -o "$work/vchroot.o"
"$cc" "$@" -c "$emu/src/linux_premigration/name_equivalence.c" -o "$work/names.o"
"$cc" "$@" -Wno-builtin-declaration-mismatch -c "$emu/src/xnu_syscall/bsd/helper/misc/readline.c" -o "$work/readline.o"
"$cc" "$@" -Wno-sign-compare -DREGION_INC="\"$work/region.inc\"" "$here/proc-regionpath-guest-host.c" \
	"$work/vchroot.o" "$work/names.o" "$work/readline.o" -o "$work/test"
TMPDIR=$work "$work/test"
