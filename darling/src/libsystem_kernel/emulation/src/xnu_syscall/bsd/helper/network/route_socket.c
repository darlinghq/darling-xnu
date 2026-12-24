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
	return fd;
}
