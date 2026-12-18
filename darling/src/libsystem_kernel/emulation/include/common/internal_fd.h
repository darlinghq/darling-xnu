#ifndef DARLING_EMULATION_COMMON_INTERNAL_FD_H
#define DARLING_EMULATION_COMMON_INTERNAL_FD_H

#include <darling/emulation/common/base.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

// A descriptor that Darling opens for its own use (the mount table, the descriptors that back a kqueue) is not one
// a macOS program has. It must not take one of the low numbers a program counts on open() and pipe() to hand out
// (a process with closed standard descriptors would otherwise find them used): it lives in the internal range, from
// here up, with close-on-exec, like the prefix descriptor of the path resolution.
#define DARLING_INTERNAL_FD_BASE 1000
#define DARLING_LINUX_F_DUPFD_CLOEXEC 1030

// Moves `fd` into the internal range and returns the new number. A negative `fd` is returned as it is, and a
// descriptor that cannot be moved (the process limit is below the range) stays where it is.
static inline int darling_internal_fd(int fd)
{
	if (fd < 0)
		return fd;
	long high = LINUX_SYSCALL(__NR_fcntl, fd, DARLING_LINUX_F_DUPFD_CLOEXEC, DARLING_INTERNAL_FD_BASE);
	if (high < 0)
		return fd;
	LINUX_SYSCALL(__NR_close, fd);
	return (int) high;
}

#endif
