#!/bin/bash
# Usage: darling/tests/run-vdso-clock.sh [source-root]
#
# Builds darling/tests/vdso-clock.c against the vDSO code of <source-root>'s clock_gettime.c, cut out verbatim,
# and runs it on the host. No Darling build and no darlingserver are needed. <source-root> defaults to this
# checkout; pass a checkout or a `git archive` of another revision to run the same test against it (that is
# how the test is shown to fail before the fix).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:-$here/../..}" && pwd)
src=$root/darling/src/libsystem_kernel/emulation/src/linux_premigration/ext/clock_gettime.c
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# everything between the declaration of _elfcalls and the definition of clock_gettime()
awk '
	on && /^VISIBLE/ { exit }
	on { print }
	/^extern struct elf_calls\* _elfcalls;/ { on = 1 }
' "$src" > "$work/clock_vdso.inc"
[ -s "$work/clock_vdso.inc" ] || { echo "run-vdso-clock: the vDSO code was not found in $src" >&2; exit 2; }

${CC:-cc} -std=gnu11 -O2 -Wall -Werror -Wno-unused-function -DCLOCK_VDSO_INC="\"$work/clock_vdso.inc\"" -o "$work/t" "$here/vdso-clock.c" -ldl
"$work/t"
