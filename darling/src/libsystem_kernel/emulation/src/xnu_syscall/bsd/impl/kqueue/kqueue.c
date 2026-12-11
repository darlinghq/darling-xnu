#include <darling/emulation/xnu_syscall/bsd/impl/kqueue/kqueue.h>

// The static dyld and PPC variants do not include libkqueue.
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
