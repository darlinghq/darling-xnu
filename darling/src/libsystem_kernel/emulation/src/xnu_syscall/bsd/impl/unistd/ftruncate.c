#include <darling/emulation/xnu_syscall/bsd/impl/unistd/ftruncate.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/posix_shm_object.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

long sys_ftruncate(int fd, long long length)
{
	int ret;

	// a shared memory object is a whole number of pages long
	if (posix_shm_round_length(length) != length) {
		struct linux_stat lstat;

#ifdef __NR_fstat64
		ret = LINUX_SYSCALL(__NR_fstat64, fd, &lstat);
#else
		ret = LINUX_SYSCALL(__NR_fstat, fd, &lstat);
#endif
		if (ret == 0 && posix_shm_is_object(&lstat))
			length = posix_shm_round_length(length);
	}

#ifdef __NR_ftruncate64
	ret = LINUX_SYSCALL(__NR_ftruncate64, fd, LL_ARG(length));
#else
	ret = LINUX_SYSCALL(__NR_ftruncate, fd, LL_ARG(length));
#endif
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);

	return ret;
}
