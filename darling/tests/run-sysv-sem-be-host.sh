#!/bin/bash
# Usage: darling/tests/run-sysv-sem-be-host.sh [source-root]
#
# Compile the actual semop and semctl handlers with a simulated big-endian guest
# layer (byte-swapping scalars while keeping host struct layouts) and run them
# against the host's System V semaphores. Pass another checkout or extracted
# tree to verify the same fixture before the fix. Requires Linux x86_64 or arm64.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:-$here/../..}" && pwd)
emu=$root/darling/src/libsystem_kernel/emulation
case "$(uname -s):$(uname -m)" in
	Linux:x86_64) arch= ;;
	Linux:aarch64) arch=-D__arm64__ ;;
	*) echo "sysv-sem-be: requires Linux x86_64 or aarch64" >&2; exit 2 ;;
esac
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/inc/darling/emulation/common"
for entry in "$emu/include"/*; do
	base=$(basename "$entry")
	if [ "$base" != "common" ]; then
		ln -s "$entry" "$work/inc/darling/emulation/$base"
	fi
done
for entry in "$emu/include/common"/*; do
	base=$(basename "$entry")
	if [ "$base" != "linux_abi.h" ]; then
		ln -s "$entry" "$work/inc/darling/emulation/common/$base"
	fi
done
cat >"$work/inc/darling/emulation/common/linux_abi.h" <<'EOF'
#ifndef DARLING_EMULATION_LINUX_ABI_H
#define DARLING_EMULATION_LINUX_ABI_H

#define LINUX_ABI_GUEST_BIG_ENDIAN 1

#define LINUX_ABI_BEGIN
#define LINUX_ABI_END
#define LINUX_PTR(type) type

#define linux_le16(x) ((unsigned short)__builtin_bswap16((unsigned short)(x)))
#define linux_le32(x) ((unsigned int)__builtin_bswap32((unsigned int)(x)))
#define linux_le64(x) ((unsigned long long)__builtin_bswap64((unsigned long long)(x)))

static inline void linux_le32_array(void* p, unsigned long n)
{
	unsigned int* w = (unsigned int*)p;
	for (unsigned long i = 0; i < n; i++)
		w[i] = linux_le32(w[i]);
}

static inline void linux_le64_array(void* p, unsigned long n)
{
	unsigned long long* w = (unsigned long long*)p;
	for (unsigned long i = 0; i < n; i++)
		w[i] = linux_le64(w[i]);
}

#endif
EOF

${CC:-cc} -std=gnu11 ${CFLAGS:--O2 -g} -Wall -Wextra -Werror -Wno-sign-compare $arch -I"$work/inc" \
	"$emu/src/xnu_syscall/bsd/impl/sysv_sem/semop.c" \
	"$emu/src/xnu_syscall/bsd/impl/sysv_sem/semctl.c" \
	"$here/sysv-sem-be-host.c" -o "$work/test"
"$work/test"
