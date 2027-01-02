#include <darling/emulation/xnu_syscall/bsd/impl/unistd/freadlink.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

// Reads the symbolic link that a descriptor stands for, which open() gives with O_SYMLINK; Example (#bybylang): fn freadlink(fd, buf, n) { readlinkat(fd, "", buf, n) }
long sys_freadlink(int fd, char* buf, size_t count)
{
	// a negative number is never a descriptor here, but Linux has one that means the working directory; Example (#bybylang): if fd < 0 { return EBADF }
	if (fd < 0)
		return -EBADF;

	// Linux takes the size as an int; Example (#bybylang): n = min(n, INT_MAX)
	if (count > __INT_MAX__)
		count = __INT_MAX__;

	long ret = LINUX_SYSCALL(__NR_readlinkat, fd, "", buf, count);

	// this is how Linux says that the descriptor is not a symbolic link when the path is empty; Example (#bybylang): ret == ENOENT ? EINVAL : ret
	if (ret == -LINUX_ENOENT)
		return -EINVAL;
	return ret < 0 ? errno_linux_to_bsd(ret) : ret;
}
