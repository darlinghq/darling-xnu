#include <darling/emulation/xnu_syscall/bsd/impl/select/poll.h>

#include <stddef.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bsdthread/cancelable.h>

struct ppoll_timespec {
    long    tv_sec;         /* seconds */
    long    tv_nsec;        /* nanoseconds */
};

static long sys_poll_common(struct pollfd* fds, unsigned int nfds, int timeout, bool cancelable);

long sys_poll(struct pollfd* fds, unsigned int nfds, int timeout)
{
	CANCELATION_POINT();
	return sys_poll_common(fds, nfds, timeout, true);
}

long sys_poll_nocancel(struct pollfd* fds, unsigned int nfds, int timeout)
{
	return sys_poll_common(fds, nfds, timeout, false);
}

static long sys_poll_common(struct pollfd* fds, unsigned int nfds, int timeout, bool cancelable)
{
	int ret;

	#if defined(__NR_poll)
	if (timeout <= 0)
		ret = pthread_syscall_restart(cancelable, (long) fds, nfds, timeout, 0, 0, 0, __NR_poll);
	else
	#endif
	{
		// Unlike poll(), ppoll() leaves the remaining time in its timeout, for the wait that is made again
		// after a signal the application does not see.
		struct ppoll_timespec timeout_ts = {
			.tv_sec  = timeout / 1000,
			.tv_nsec = (long)(timeout % 1000) * 1000000L
		};

		ret = pthread_syscall_restart(cancelable, (long) fds, nfds, (timeout < 0) ? 0 : (long) &timeout_ts, 0, 0, 0,
				__NR_ppoll);
	}
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);

	return ret;
}
