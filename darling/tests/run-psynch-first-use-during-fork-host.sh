#!/bin/sh
# Usage: darling/tests/run-psynch-first-use-during-fork-host.sh [source-root]
# Run on a Linux host. The functions under test are cut out of psynch/ksyn/ksyn_kern.c.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:-$here/../..}" && pwd)
source=$root/darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/psynch/ksyn/ksyn_kern.c
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

for f in 'void ksyn_lock' 'void ksyn_unlock' 'bool ksyn_init' 'void ksyn_prefork' 'void ksyn_postfork_parent'; do
    awk -v start="$f(" 'index($0, start) == 1 { on = 1 } on { print } on && /^}/ { exit }' "$source"
done > "$work/ksyn.inc"

${CC:-cc} -std=gnu11 ${CFLAGS:--O2 -g} -Wall -Werror -pthread -I"$work" "$here/psynch-first-use-during-fork-host.c" -o "$work/test"
timeout 10 "$work/test"
