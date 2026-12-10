#include <darling/emulation/xnu_syscall/bsd/impl/unistd/pwritev.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/iovec.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bsdthread/cancelable.h>

static long sys_pwritev_common(int fd, struct iovec* iovp, unsigned int len, long long ofs, bool cancelable);

long sys_pwritev(int fd, struct iovec* iovp, unsigned int len, long long ofs)
{
	CANCELATION_POINT();
	return sys_pwritev_common(fd, iovp, len, ofs, true);
}

long sys_pwritev_nocancel(int fd, struct iovec* iovp, unsigned int len, long long ofs)
{
	return sys_pwritev_common(fd, iovp, len, ofs, false);
}

static long sys_pwritev_common(int fd, struct iovec* iovp, unsigned int len, long long ofs, bool cancelable)
{
	long ret;

	struct linux_iovec_copy copy;
	void* liov;

	ret = iovec_to_linux(iovp, len, &copy, &liov);
	if (ret < 0)
		return ret;

	ret = LINUX_SYSCALL_C(cancelable, __NR_pwritev, fd, liov, len, LL_ARG(ofs));
	iovec_linux_release(&copy);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	return ret;
}
