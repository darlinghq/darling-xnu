#include <darling/emulation/xnu_syscall/bsd/impl/network/sendto.h>

#include <sys/errno.h>
#include <sys/uio.h>
#include <stddef.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/network/duct.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/linux_premigration/signal/sigexc.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/duct.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bsdthread/cancelable.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/nosigpipe.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/route_socket.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/writev.h>

extern void *memcpy(void *dest, const void *src, __SIZE_TYPE__ n);

static long sys_sendto_common(int fd, const void* buffer, unsigned long length,
		int flags, const void* sockaddr, int socklen, bool cancelable);

long sys_sendto(int fd, const void* buffer, unsigned long length,
		int flags, const void* sockaddr, int socklen)
{
	CANCELATION_POINT();
	return sys_sendto_common(fd, buffer, length, flags, sockaddr, socklen, true);
}

long sys_sendto_nocancel(int fd, const void* buffer, unsigned long length,
		int flags, const void* sockaddr, int socklen)
{
	return sys_sendto_common(fd, buffer, length, flags, sockaddr, socklen, false);
}

static long sys_sendto_common(int fd, const void* buffer, unsigned long length,
		int flags, const void* sockaddr, int socklen, bool cancelable)
{
	uintptr_t interruptions = sigexc_interruptions();
	long ret = sys_sendto_once(fd, buffer, length, flags, sockaddr, socklen, cancelable);

	if (ret > 0 && ret < length) {
		struct iovec all = { (void*) buffer, length };
		ret = iovec_write_rest(fd, &all, 1, ret, flags, cancelable, interruptions);
	}
	return ret;
}

long sys_sendto_once(int fd, const void* buffer, unsigned long length,
		int flags, const void* sockaddr, int socklen, bool cancelable)
{
	int ret, linux_flags;

	struct sockaddr_fixup* fixed = NULL;
	int dir_fd = -1;

	if (socklen > 512)
		return -EINVAL;

	if (sockaddr != NULL) {
		fixed = __builtin_alloca(sockaddr_fixup_size_from_bsd(sockaddr, socklen));
		ret = socklen = sockaddr_fixup_from_bsd_for_call(fixed, sockaddr, socklen, &dir_fd);
		if (ret < 0)
			return ret;
	}

	linux_flags = msgflags_bsd_to_linux(flags);
	bool local_datagram = socket_is_local_datagram(fd);
	if (local_datagram)
		linux_flags |= LINUX_MSG_DONTWAIT;
	if (nosigpipe_get(fd))
		linux_flags |= LINUX_MSG_NOSIGNAL;

#ifdef __NR_socketcall
	ret = LINUX_SOCKETCALL_C(cancelable, LINUX_SYS_SENDTO, fd, buffer, length, linux_flags, fixed, socklen);
#else
	ret = LINUX_SYSCALL_C(cancelable, __NR_sendto, fd, buffer, length,
			linux_flags, fixed, socklen);
#endif
	sockaddr_fixup_release(dir_fd);

	if (ret < 0) {
		ret = errno_linux_to_bsd(ret);
		if (local_datagram && ret == -EAGAIN)
			ret = -ENOBUFS;
	} else
		route_socket_written(fd);

	return ret;
}
