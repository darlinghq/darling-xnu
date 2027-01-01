#include <darling/emulation/xnu_syscall/bsd/impl/unistd/writev.h>

#include <stddef.h>
#include <sys/errno.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/uio.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/iovec.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/linux_premigration/signal/sigexc.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bsdthread/cancelable.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/nosigpipe.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/route_socket.h>
#include <darling/emulation/xnu_syscall/bsd/impl/network/getsockopt.h>
#include <darling/emulation/xnu_syscall/bsd/impl/network/sendmsg.h>
#include <darling/emulation/xnu_syscall/bsd/impl/network/sendto.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/write.h>

static long sys_writev_common(int fd, struct iovec* iovp, unsigned int len, bool cancelable);

long sys_writev(int fd, struct iovec* iovp, unsigned int len)
{
	CANCELATION_POINT();
	return sys_writev_common(fd, iovp, len, true);
}

long sys_writev_nocancel(int fd, struct iovec* iovp, unsigned int len)
{
	return sys_writev_common(fd, iovp, len, false);
}

static bool has_send_timeout(int fd)
{
	struct timeval timeout = { 0, 0 };
	int length = sizeof(timeout);

	return sys_getsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, &length) == 0
		&& (timeout.tv_sec != 0 || timeout.tv_usec != 0);
}

long iovec_write_rest(int fd, const struct iovec* iov, long count, long done, int flags, bool cancelable,
		uintptr_t interruptions)
{
	size_t skip = done;

	// a send timeout would start again with every attempt: the caller gets the part, as when the time is up
	if (!sigexc_only_unseen_since(interruptions) || has_send_timeout(fd))
		return done;

	for (long i = 0; i < count; i++)
	{
		while (skip < iov[i].iov_len)
		{
			const char* rest = (const char*) iov[i].iov_base + skip;
			size_t left = iov[i].iov_len - skip;

			interruptions = sigexc_interruptions();
			long written = flags == IOVEC_NO_SOCKET ? sys_write_once(fd, rest, left, cancelable)
				: sys_sendto_once(fd, rest, left, flags, NULL, 0, cancelable);
			if (written <= 0)
				return done;
			done += written;
			skip += written;
			if (written < left && !sigexc_only_unseen_since(interruptions))
				return done;
		}
		skip -= iov[i].iov_len;
	}
	return done;
}

static long sys_writev_common(int fd, struct iovec* iovp, unsigned int len, bool cancelable)
{
	int ret;
	uintptr_t interruptions = sigexc_interruptions();

	bool nosigpipe = nosigpipe_get(fd);
	if (nosigpipe)
	{
		// See sys_write_common(). sendmsg() limits the vector to IOV_MAX
		// entries with EMSGSIZE where writev() fails with EINVAL.
		struct bsd_msghdr msg = { .msg_iov = iovp, .msg_iovlen = len };
		long sent = cancelable ? sys_sendmsg(fd, &msg, 0) : sys_sendmsg_nocancel(fd, &msg, 0);
		if (sent != -ENOTSOCK)
			return sent;
	}

	struct linux_iovec_copy copy;
	void* liov;

	ret = iovec_to_linux(iovp, len, &copy, &liov);
	if (ret < 0)
		return ret;

	struct nosigpipe_guard guard;
	if (nosigpipe)
		nosigpipe_guard_begin(&guard);
	ret = LINUX_SYSCALL_C(cancelable, __NR_writev, fd, liov, len);
	if (nosigpipe)
		nosigpipe_guard_end(&guard, true);
	iovec_linux_release(&copy);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	route_socket_written(fd);
	if (ret > 0)
		ret = iovec_write_rest(fd, iovp, len, ret, IOVEC_NO_SOCKET, cancelable, interruptions);
	return ret;
}
