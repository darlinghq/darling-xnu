#include <libsimple/lock.h>
#include <darling/emulation/xnu_syscall/bsd/impl/kqueue/kqueue.h>
#include "../psynch/ksyn/ksyn_thread.h"

// The static dyld and PPC variants do not include libkqueue.
int kqueue_impl(void);
__attribute__((weak, visibility("default")))
int kqueue_close(int fd)
{
	return 0;
}

__attribute__((weak, visibility("default")))
void kqueue_closed_fd(int fd)
{
}

__attribute__((weak, visibility("default")))
void kqueue_atfork(void)
{
}

__attribute__((weak, visibility("default")))
void kqueue_prefork(void)
{
}

__attribute__((weak, visibility("default")))
void kqueue_postfork(bool child)
{
}

// The signal mask of the thread that holds the kqueues for a fork; written while it holds them.
// One fork at a time between prepare and parent: fork() gives the kqueues back before libSystem calls the parent hook,
// and another thread's prepare must not replace the saved signal mask meanwhile.
static libsimple_lock_t fork_hooks_lock = LIBSIMPLE_LOCK_INITIALIZER;
static unsigned long long fork_sigmask;

// libSystem calls these around fork() and posix_spawn(), outside its locks for the allocator and the C library: a
// thread inside a kqueue can be waiting for one of those, and the fork holds the kqueues still (kqueue_prefork()).
__attribute__((visibility("default")))
void __darling_kqueue_fork_prepare(void)
{
	unsigned long long sigmask;

	// A signal handler that closes a descriptor needs the locks kqueue_prefork() holds.
	ksyn_block_signals(&sigmask);
	libsimple_lock_lock(&fork_hooks_lock);
	kqueue_prefork();
	fork_sigmask = sigmask;
}

__attribute__((visibility("default")))
void __darling_kqueue_fork_parent(void)
{
	unsigned long long sigmask = fork_sigmask;

	kqueue_postfork(false);
	libsimple_lock_unlock(&fork_hooks_lock);
	ksyn_restore_signals(&sigmask);
}

// In the child fork() has already made the locks anew (kqueue_postfork(true)); this gives the signals back.
__attribute__((visibility("default")))
void __darling_kqueue_fork_child(void)
{
	unsigned long long sigmask = fork_sigmask;

	libsimple_lock_init(&fork_hooks_lock);
	ksyn_restore_signals(&sigmask);
}

// libkqueue provides the kqueue whose descriptor stays in the internal range (libdispatch's own); without libkqueue
// there is only the ordinary one
__attribute__((weak, visibility("default")))
int __darling_kqueue_internal(void)
{
	return kqueue_impl();
}

#include <stddef.h>
#include <sys/errno.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/nofile_limit.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>

int __attribute__((weak)) __attribute__((visibility("default"))) kqueue_impl(void)
{
	__simple_printf("No kqueue implementation?!\n");
	return -ENOSYS;
}

long sys_kqueue(void)
{
	int ret = kqueue_impl();
	if (ret < 0)
		ret = -errno;
	else if (nofile_limit_exceeded(ret)) {
		// through libkqueue, which owns the descriptor
		sys_close_nocancel(ret);
		ret = -EMFILE;
	}
	return ret;
}
