#include <darling/emulation/xnu_syscall/bsd/helper/xattr/rsrc_fork.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/dup2.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/fcntl/fcntl.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/other/mach/lkm.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/common/guarded/table.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/nofile_limit.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bpf/bpf_device.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/fd_confined.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/nosigpipe.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/route_socket.h>
#include <darling/emulation/xnu_syscall/bsd/impl/kqueue/kqueue.h>

extern void kqueue_dup(int oldfd, int newfd);

static long dup2_once(int fd_from, int fd_to)
{
	#if defined(__NR_dup2)
		return LINUX_SYSCALL2(__NR_dup2, fd_from, fd_to);
	#else
		// It's not clear if 0 is offically a valid flag argument.
		// But we don't really have a choice.
		return LINUX_SYSCALL(__NR_dup3, fd_from, fd_to, 0);
	#endif
}

// QUIRK: dup2() onto a number that an unfinished open() of another thread has taken waits for that open() and then
// replaces its descriptor. Linux fails with EBUSY instead (dup2(2) of Linux), which is not an error of dup2(2) here.
// Not documented. Evidence: observed on macOS 26.7.3 and 27.3 with an open() that waits for a FIFO's writer (tier 2).
// Test: darling/tests/dup2-during-open.c
static long dup2_after_open(int fd_from, int fd_to)
{
	long ret;

	while ((ret = dup2_once(fd_from, fd_to)) == -LINUX_EBUSY) {
		struct { long tv_sec; long tv_nsec; } pause = { 0, 1000000 };
		// a signal ends the wait: EINTR is an error of dup2(2)
		if (LINUX_SYSCALL(__NR_nanosleep, &pause, NULL) == -LINUX_EINTR)
			return -LINUX_EINTR;
	}
	return ret;
}

long sys_dup2(int fd_from, int fd_to)
{
	int ret;

	// dup2(2): EBADF for negative descriptors or a target beyond the descriptor limit
	if (fd_from < 0 || fd_to < 0 || nofile_limit_exceeded(fd_to))
		return -EBADF;

	if (fd_from != fd_to && guard_table_check(fd_to, guard_flag_prevent_close)) {
		__simple_kprintf("*** Someone tried to close a guarded FD (%d) via dup2! ***", fd_to);
		__simple_abort();
	}

	// what fd_to stands for goes away with the call
	if (rsrc_fork_count && fd_from != fd_to && rsrc_fork_is(fd_to) && LINUX_SYSCALL(__NR_fcntl, fd_from, LINUX_F_GETFD, 0) >= 0)
		rsrc_fork_close(fd_to);

	#if defined(__NR_dup2)
		ret = dup2_after_open(fd_from, fd_to);
	#else
		if (fd_from == fd_to) {
			// dup3() fails with EINVAL when oldfd == newfd without checking
			// whether oldfd is open; validate via F_GETFD and preserve FD_CLOEXEC.
			#ifdef __NR_fcntl64
				ret = LINUX_SYSCALL(__NR_fcntl64, fd_from, LINUX_F_GETFD, 0);
			#else
				ret = LINUX_SYSCALL(__NR_fcntl, fd_from, LINUX_F_GETFD, 0);
			#endif
			if (ret >= 0)
				ret = fd_to;
		} else {
			ret = dup2_after_open(fd_from, fd_to);
		}
	#endif
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);
	else if (fd_from != fd_to) {
		// fd_to was closed and now refers to fd_from's file: libkqueue's registrations
		// of the old file must not follow the number. The replacement is atomic, so no
		// other thread can get fd_to in between, unlike with close().
		kqueue_closed_fd(fd_to);
		kqueue_dup(fd_from, fd_to);
		bpf_device_close(fd_to);
		bpf_device_dup(fd_from, fd_to);
		nosigpipe_dup(fd_from, fd_to);
		route_socket_close(fd_to);
		route_socket_dup(fd_from, fd_to);
		fd_confined_dup(fd_from, fd_to);
		if (rsrc_fork_count)
			rsrc_fork_dup(fd_from, fd_to);
	}

	return ret;
}
