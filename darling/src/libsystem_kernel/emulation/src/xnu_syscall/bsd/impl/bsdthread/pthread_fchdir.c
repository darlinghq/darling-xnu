#include <darling/emulation/xnu_syscall/bsd/impl/bsdthread/pthread_fchdir.h>

#include <stddef.h>
#include <sys/fcntl.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/other/mach/lkm.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/fcntl.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>
#include <darling/emulation/common/bsdthread/per_thread_wd.h>

long sys_pthread_fchdir(int newfd)
{
	int fd = get_perthread_wd();

	if (newfd == -1)
		newfd = LINUX_AT_FDCWD; // return to per-process wd
	else
	{
		newfd = sys_fcntl_nocancel(newfd, F_DUPFD_CLOEXEC, 0);
		if (newfd < 0)
			return newfd;
	}

	set_perthread_wd(newfd);
	if (fd != LINUX_AT_FDCWD && fd != newfd)
		close_internal(fd);
	return 0;
}
