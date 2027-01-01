#!/bin/bash
# Usage: darling/tests/run-guest-uid-host.sh [source-root]
# Builds getuid.c and settid.c of <source-root> (default: this checkout) on Linux against a model of darlingserver and
# of capget/capset: which capabilities each guest user ID leaves effective.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:-$here/../..}" && pwd)
emu=$root/darling/src/libsystem_kernel/emulation
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

mkdir -p "$work/real/darling" "$work/stub/darling/emulation/common" "$work/stub/libsimple" "$work/stub/darlingserver" \
	"$work/stub/darling/emulation/linux_premigration/linux-syscalls"
ln -s "$emu/include" "$work/real/darling/emulation"
cat > "$work/stub/darling/emulation/common/base.h" <<'STUB'
long fake_syscall(long nr, ...);
#define LINUX_SYSCALL(...) fake_syscall(__VA_ARGS__)
STUB
cat > "$work/stub/libsimple/lock.h" <<'STUB'
typedef int libsimple_rwlock_t;
#define LIBSIMPLE_RWLOCK_INITIALIZER 0
static inline void libsimple_rwlock_init(libsimple_rwlock_t* l) { *l = 0; }
static inline void libsimple_rwlock_lock_read(libsimple_rwlock_t* l) { if (*l) __builtin_trap(); }
static inline void libsimple_rwlock_unlock_read(libsimple_rwlock_t* l) { (void) l; }
static inline void libsimple_rwlock_lock_write(libsimple_rwlock_t* l) { if (*l) __builtin_trap(); *l = 1; }
static inline void libsimple_rwlock_unlock_write(libsimple_rwlock_t* l) { *l = 0; }
STUB
echo '#include <sys/syscall.h>' > "$work/stub/darling/emulation/linux_premigration/linux-syscalls/linux.h"
echo 'void __simple_abort(void);' > "$work/stub/darling/emulation/common/simple.h"
echo 'int dserver_rpc_uidgid(int uid, int gid, int* old_uid, int* old_gid);' > "$work/stub/darlingserver/rpc.h"

${CC:-cc} -std=gnu11 -O1 -g -Wall -I"$work/stub" -I"$work/real" -o "$work/test" "$here/guest-uid-host.c" \
	"$emu/src/xnu_syscall/bsd/impl/unistd/getuid.c" "$emu/src/xnu_syscall/bsd/impl/unistd/settid.c"
"$work/test"
