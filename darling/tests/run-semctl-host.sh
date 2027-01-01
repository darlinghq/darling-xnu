#!/bin/bash
# Usage: darling/tests/run-semctl-host.sh [source-root]
#
# Compile the actual semctl handler and run it against the host's System V
# semaphores. Pass another checkout or git archive to run this same fixture
# before the fix. Requires a 64-bit x86 or arm Linux host.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:-$here/../..}" && pwd)
emu=$root/darling/src/libsystem_kernel/emulation
case "$(uname -s):$(uname -m)" in
	Linux:x86_64) arch= ;;
	Linux:aarch64) arch=-D__arm64__ ;;
	*) echo "semctl: requires Linux x86_64 or aarch64" >&2; exit 2 ;;
esac
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/inc/darling"
ln -s "$emu/include" "$work/inc/darling/emulation"

# the handler compares a signed command with sizeof
${CC:-cc} -std=gnu11 ${CFLAGS:--O2 -g} -Wall -Wextra -Werror -Wno-sign-compare $arch -I"$work/inc" \
	"$emu/src/xnu_syscall/bsd/impl/sysv_sem/semctl.c" "$here/semctl-host.c" -o "$work/test"
"$work/test"
