#!/bin/bash
# Usage: darling/tests/run-posix-spawn-reap-host.sh [source-root]
# Builds the exec pipe handling of posix_spawn.c of <source-root> (default: this checkout) on Linux, without a Darling
# build or darlingserver. Pass an older checkout to run the same test before the fix.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:-$here/../..}" && pwd)
source=$root/darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/process/posix_spawn.c
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# Missing boundaries are an error, not a pass.
awk '/^enum \{ spawn_record_version / { print; getline; print; found = 1 } END { if (!found) exit 2 }' \
	"$source" > "$work/spawn_record.inc"
awk '
	/\/\/ records until execve\(\) closes the pipe/ { parent = 1 }
	parent && /POSIX_SPAWN_START_SUSPENDED\)\)$/ { found = 1; exit }
	parent { print }
	END { if (!found) exit 2 }
' "$source" > "$work/spawn_parent.inc"

${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror -DSPAWN_RECORD_INC="\"$work/spawn_record.inc\"" \
	-DSPAWN_PARENT_INC="\"$work/spawn_parent.inc\"" -o "$work/test" "$here/posix-spawn-reap-host.c"
"$work/test"
