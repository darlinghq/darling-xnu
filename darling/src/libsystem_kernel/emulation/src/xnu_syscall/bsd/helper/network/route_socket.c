/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 Lubos Dolezel */
#include <darling/emulation/xnu_syscall/bsd/helper/network/route_socket.h>

#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/socket.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/nofile_limit.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/nosigpipe.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/fcntl.h>
#include <darlingserver/rpc.h>

// A PF_ROUTE socket (route(4)) is a socket pair whose other end darlingserver
// holds: it reads the routing messages written to the socket and writes the
// answers back. The protocol only selects which address family of unsolicited
// messages a socket wants, and darlingserver sends none, so any is accepted.
// Test: darling/tests/route-socket-get.c

// Route socket descriptors, so that a write to one can wait for its answer.
// As with SO_NOSIGPIPE (nosigpipe.c), a bitmap indexed by descriptor: dup
// copies the bit, fork copies the memory, execve forgets it. A descriptor
// that is not in the bitmap still works; its answers just come
// asynchronously. A stale bit costs one call to darlingserver, which finds
// no route socket behind the descriptor and does nothing.
#define ROUTE_SOCKET_MAX_FDS	65536
#define ROUTE_SOCKET_WORD_BITS	(8 * sizeof(unsigned long))

static unsigned long route_socket_bits[ROUTE_SOCKET_MAX_FDS / ROUTE_SOCKET_WORD_BITS];
volatile int route_socket_fd_count = 0;

#define WORD(fd)	route_socket_bits[(unsigned int)(fd) / ROUTE_SOCKET_WORD_BITS]
#define BIT(fd)		(1UL << ((unsigned int)(fd) % ROUTE_SOCKET_WORD_BITS))

static int route_socket_tracked(int fd)
{
	if (fd < 0 || fd >= ROUTE_SOCKET_MAX_FDS)
		return 0;
	return (__atomic_load_n(&WORD(fd), __ATOMIC_RELAXED) & BIT(fd)) != 0;
}

static void route_socket_track(int fd, int on)
{
	if (fd < 0 || fd >= ROUTE_SOCKET_MAX_FDS)
		return;
	unsigned long old;
	if (on)
		old = __atomic_fetch_or(&WORD(fd), BIT(fd), __ATOMIC_RELAXED);
	else
		old = __atomic_fetch_and(&WORD(fd), ~BIT(fd), __ATOMIC_RELAXED);
	if (on && !(old & BIT(fd)))
		__atomic_add_fetch(&route_socket_fd_count, 1, __ATOMIC_RELAXED);
	else if (!on && (old & BIT(fd)))
		__atomic_sub_fetch(&route_socket_fd_count, 1, __ATOMIC_RELAXED);
}

void route_socket_written(int fd)
{
	if (__atomic_load_n(&route_socket_fd_count, __ATOMIC_RELAXED) == 0 || !route_socket_tracked(fd))
		return;
	// Nothing to report if this fails: the answers then arrive later.
	dserver_rpc_route_socket_sync(fd);
}

void route_socket_close(int fd)
{
	if (route_socket_tracked(fd))
		route_socket_track(fd, 0);
}

void route_socket_dup(int oldfd, int newfd)
{
	if (oldfd != newfd)
		route_socket_track(newfd, route_socket_tracked(oldfd));
}
int route_socket_open(int type, int protocol)
{
	(void) protocol;
	if (type != SOCK_RAW)
		return -EPROTONOSUPPORT;

	int fd = -1;
	int status = dserver_rpc_route_socket_open(&fd);
	if (status < 0)
		return errno_linux_to_bsd(status);
	fd = nofile_limit_check_new(fd);
	if (fd < 0)
		return fd;

	// The descriptor arrives close-on-exec; a socket(2) descriptor is not.
	status = sys_fcntl_nocancel(fd, F_SETFD, 0);
	if (status < 0) {
		LINUX_SYSCALL(__NR_close, fd);
		return status;
	}
	nosigpipe_created(fd);
	route_socket_track(fd, 1);
	return fd;
}
