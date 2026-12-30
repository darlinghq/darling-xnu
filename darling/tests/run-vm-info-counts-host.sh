#!/bin/bash
# Usage: darling/tests/run-vm-info-counts-host.sh [source-root]
#
# Check the HOST_VM_INFO64 counts for every guest architecture. Needs clang.
# Pass another checkout to run this same fixture before the fix.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:-$here/../..}" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cc=${CC:-clang}

# Only the two headers under test are real. What they include is stubbed, so
# that no SDK is needed.
mkdir -p "$work/mach/machine" "$work/sys"
ln -s "$root/osfmk/mach/host_info.h" "$root/osfmk/mach/vm_statistics.h" "$work/mach/"
cat > "$work/mach/machine/vm_types.h" <<'END'
#include <stdint.h>
typedef unsigned int natural_t;
typedef int integer_t, boolean_t;
END
cat > "$work/mach/machine.h" <<'END'
typedef integer_t cpu_type_t, cpu_subtype_t, cpu_threadtype_t;
#define CPU_STATE_MAX 4
END
printf '#include <mach/machine/vm_types.h>\ntypedef natural_t mach_msg_type_number_t;\n' > "$work/mach/message.h"
echo 'typedef struct { integer_t seconds, microseconds; } time_value_t;' > "$work/mach/time_value.h"
echo 'typedef int kern_return_t;' > "$work/mach/machine/kern_return.h"
printf '#define __BEGIN_DECLS\n#define __END_DECLS\n' > "$work/sys/cdefs.h"

for target in x86_64-apple-macos10.15 i386-apple-macos10.13 arm64-apple-macos11 powerpc-unknown-linux-gnu; do
	for lang in c c++; do
		"$cc" -target $target -x $lang -fsyntax-only -nostdinc -isystem "$("$cc" -print-resource-dir)/include" \
			-I "$work" "$here/vm-info-counts.c" || { echo "FAIL: $target $lang" >&2; exit 1; }
	done
done
echo "vm-info-counts: ok"
