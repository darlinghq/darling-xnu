/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 Lubos Dolezel */
#include <darling/emulation/xnu_syscall/bsd/impl/network/necp.h>

#include <sys/errno.h>
#include <sys/fcntl.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/nofile_limit.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/fcntl.h>
#include <darlingserver/rpc.h>

// Network Extension Control Policy (NECP) descriptors (syscalls 501, 502, 522
// and 523; bsd/net/necp.h and bsd/net/necp_client.c in the xnu sources)
// belong to darlingserver, which evaluates clients against the host's
// interfaces and routes. A descriptor is a socket whose other end
// darlingserver holds; like the kernel's, it is close-on-exec, and it is
// readable while one of its clients has a result that has not been read.
// Test: darling/tests/necp-client.c

static long necp_descriptor(int status, int fd)
{
	if (status < 0)
		return errno_linux_to_bsd(status);
	fd = nofile_limit_check_new(fd);
	if (fd < 0)
		return fd;
	status = sys_fcntl_nocancel(fd, F_SETFD, FD_CLOEXEC);
	if (status < 0) {
		LINUX_SYSCALL(__NR_close, fd);
		return status;
	}
	return fd;
}

// A descriptor that is not open fails with EBADF, as in the kernel, before
// darlingserver is asked (which cannot be sent a closed descriptor).
static int necp_check_open(int fd)
{
	int status = sys_fcntl_nocancel(fd, F_GETFD, 0);
	return status < 0 ? status : 0;
}

long sys_necp_open(int flags)
{
	int fd = -1;
	int status = dserver_rpc_necp_open(flags, &fd);
	return necp_descriptor(status, fd);
}

long sys_necp_client_action(int necp_fd, uint32_t action, uint8_t* client_id, size_t client_id_len, uint8_t* buffer, size_t buffer_size)
{
	int64_t result = 0;
	int status = necp_check_open(necp_fd);
	if (status < 0)
		return status;
	status = dserver_rpc_necp_client_action(necp_fd, action, client_id, client_id_len, buffer, buffer_size, &result);
	if (status < 0)
		return errno_linux_to_bsd(status);
	return result;
}

long sys_necp_session_open(int flags)
{
	int fd = -1;
	int status = dserver_rpc_necp_session_open(flags, &fd);
	return necp_descriptor(status, fd);
}

long sys_necp_session_action(int necp_fd, uint32_t action, const uint8_t* in_buffer, size_t in_buffer_length, uint8_t* out_buffer, size_t out_buffer_length)
{
	int status = necp_check_open(necp_fd);
	if (status < 0)
		return status;
	status = dserver_rpc_necp_session_action(necp_fd, action, in_buffer, in_buffer_length, out_buffer, out_buffer_length);
	return status < 0 ? errno_linux_to_bsd(status) : 0;
}
