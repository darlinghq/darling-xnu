#include <darling/emulation/xnu_syscall/bsd/impl/unistd/readv.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/iovec.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bsdthread/cancelable.h>

static long sys_readv_common(int fd, struct iovec* iovp, unsigned int len, bool cancelable);

long sys_readv(int fd, struct iovec* iovp, unsigned int len)
{
	CANCELATION_POINT();
	return sys_readv_common(fd, iovp, len, true);
}

long sys_readv_nocancel(int fd, struct iovec* iovp, unsigned int len)
{
	return sys_readv_common(fd, iovp, len, false);
}

static long sys_readv_common(int fd, struct iovec* iovp, unsigned int len, bool cancelable)
{
	int ret;

	struct linux_iovec_copy copy;
	void* liov;

	ret = iovec_to_linux(iovp, len, &copy, &liov);
	if (ret < 0)
		return ret;

	ret = LINUX_SYSCALL_C(cancelable, __NR_readv, fd, liov, len);
	iovec_linux_release(&copy);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	return ret;
}
