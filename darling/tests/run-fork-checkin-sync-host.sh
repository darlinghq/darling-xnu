#!/bin/bash
# Usage: darling/tests/run-fork-checkin-sync-host.sh [fork.c-path]
# Compiles the given fork.c (default: this checkout's) against stand-ins modeling
# darlingserver's per-process fork-wait semaphore and runs the host regression test.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
emu=$root/darling/src/libsystem_kernel/emulation
fork_c=${1:-$emu/src/xnu_syscall/bsd/impl/process/fork.c}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
arch=
case "$(uname -s):$(uname -m)" in
	Linux:x86_64) ;;
	Linux:aarch64) arch=-D__arm64__ ;;
	*) echo "fork-checkin-sync: requires Linux x86_64 or aarch64" >&2; exit 2 ;;
esac
mkdir -p "$work/inc/darling" "$work/inc/os" "$work/inc/libsimple" "$work/inc/darlingserver" "$work/inc/pthread" "$work/inc/sys" "$work/inc/mach"
ln -s "$emu/include" "$work/inc/darling/emulation"
cat > "$work/inc/sys/signal.h" <<'EOF'
typedef struct { unsigned long bits; } sigset_t;
EOF
cat > "$work/inc/pthread/tsd_private.h" <<'EOF'
#include <stdint.h>
#define _PTHREAD_TSD_SLOT_PTHREAD_SELF 0
#define __PTK_DARLING_KEY0 1
#define __PTK_DARLING_KEY1 2
#define __PTK_DARLING_KEY2 3
#define __PTK_DARLING_KEY3 4
#define __PTK_DARLING_KEY4 5
static inline uintptr_t _pthread_getspecific_direct(unsigned long slot) { (void)slot; return 0; }
static inline void _pthread_setspecific_direct(unsigned long slot, void* val) { (void)slot; (void)val; }
EOF
cat > "$work/inc/elfcalls.h" <<'EOF'
#include <stdbool.h>
typedef void* darling_thread_create_callbacks_t;
struct elf_calls { int unused; };
EOF
cat > "$work/inc/sys/event.h" <<'EOF'
struct kevent_qos_s;
struct kevent64_s;
EOF
cat > "$work/inc/_libkernel_init.h" <<'EOF'
typedef void* _libkernel_functions_t;
extern void* _darling_libkernel_functions;
EOF
: > "$work/inc/os/tsd.h"
cat > "$work/inc/libsimple/lock.h" <<'EOF'
#include <pthread.h>
typedef pthread_mutex_t libsimple_lock_t;
#define LIBSIMPLE_LOCK_INITIALIZER PTHREAD_MUTEX_INITIALIZER
static inline void libsimple_lock_init(libsimple_lock_t* l) { pthread_mutex_init(l, NULL); }
static inline void libsimple_lock_lock(libsimple_lock_t* l) { pthread_mutex_lock(l); }
static inline void libsimple_lock_unlock(libsimple_lock_t* l) { pthread_mutex_unlock(l); }
EOF
cat > "$work/inc/mach/message.h" <<'EOF'
typedef struct { int unused; } mach_msg_header_t;
typedef int mach_msg_option_t;
typedef unsigned int mach_msg_size_t;
typedef unsigned int mach_port_name_t;
typedef unsigned int mach_msg_timeout_t;
typedef int mach_msg_return_t;
EOF
cat > "$work/inc/darlingserver/rpc.h" <<'EOF'
#pragma once
#include <stdbool.h>
typedef int dserver_callnum_t;
int dserver_rpc_checkin(bool is_fork, int parent_pid, void* stack_hint, int lifetime_fd);
int dserver_rpc_fork_wait_for_child(void);
EOF
"${CC:-cc}" -std=gnu99 ${CFLAGS:--O2 -g} -Wall -Wextra -Werror -Wno-attributes -Ulinux -DENOTCAPABLE=107 -pthread $arch -I"$work/inc" -c "$fork_c" -o "$work/fork.o"
"${CC:-cc}" -std=gnu11 ${CFLAGS:--O2 -g} -Wall -Wextra -Werror -Wno-attributes -pthread $arch -I"$work/inc" -c "$here/fork-checkin-sync-host.c" -o "$work/test.o"
"${CC:-cc}" -pthread "$work/fork.o" "$work/test.o" -o "$work/test"
"$work/test"
