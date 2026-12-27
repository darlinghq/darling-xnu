/* Copyright (C) 2026 Lubos Dolezel */
#include <darling/emulation/xnu_syscall/bsd/helper/network/local_peercred.h>

#include <stddef.h>
#include <stdint.h>
#include <sys/errno.h>
#include <sys/poll.h>
#include <sys/ucred.h>
#include <sys/un.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/network/getsockopt.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

#include <darlingserver/rpc.h>

extern void* memcpy(void*, const void*, __SIZE_TYPE__);
extern void* memset(void*, int, __SIZE_TYPE__);

#define LINUX_AF_UNIX 1
#define LINUX_SOCK_DGRAM 2

struct linux_ucred
{
	int pid;
	uint32_t uid;
	uint32_t gid;
};

static long linux_socket_option(int fd, int name, void* value, unsigned int len)
{
#ifdef __NR_socketcall
	return LINUX_SOCKETCALL(LINUX_SYS_GETSOCKOPT, fd, LINUX_SOL_SOCKET, name, (long)value, (long)&len, 0);
#else
	return LINUX_SYSCALL(__NR_getsockopt, fd, LINUX_SOL_SOCKET, name, value, &len);
#endif
}

// LOCAL_PEERPID and LOCAL_PEEREPID (the same here: a socket cannot be used on behalf of another process, SO_DELEGATED).
// Linux names the process that connected, listened or called socketpair(), in the caller's PID namespace, which is the
// guest's. macOS names the last process that used the peer's end; Linux does not record that.
// Test: darling/tests/local-peerpid.c
static long local_peerpid_get(int fd, int pid, void* optval, int* optlen)
{
	// macOS forgets the peer when it closes its end, Linux does not. (The state is the same after a shutdown() of both
	// directions, where macOS still has the peer.) The end of a datagram pair does not report that its peer is closed.
	struct pollfd pfd = { .fd = fd };
	struct { long sec, nsec; } now = { 0 };
	long ret = LINUX_SYSCALL(__NR_ppoll, &pfd, 1, &now, NULL, 0);
	if (ret < 0)
		return errno_linux_to_bsd(ret);
	if (pfd.revents & POLLHUP)
		return -ENOTCONN;

	if (optval == NULL)
	{
		*optlen = 0;
		return 0;
	}
	// macOS takes a negative length for a large one
	if ((unsigned int)*optlen > sizeof(pid))
		*optlen = sizeof(pid);
	memcpy(optval, &pid, *optlen);
	return 0;
}

long local_peercred_get(int fd, int optname, void* optval, int* optlen)
{
	int domain = 0, type = 0, listening = 0;
	struct linux_ucred peer = { 0 };
	long ret;

	ret = linux_socket_option(fd, LINUX_SO_DOMAIN, &domain, sizeof(domain));
	if (ret < 0)
		return errno_linux_to_bsd(ret);
	if (domain != LINUX_AF_UNIX)
		return LOCAL_PEERCRED_NOT_LOCAL;
	if (optlen == NULL)
		return -EFAULT;

	// The errors are those of macOS 10.14: datagram sockets have no peer credentials, and a
	// stream socket has them only once connected (a listening one is not).
	ret = linux_socket_option(fd, LINUX_SO_TYPE, &type, sizeof(type));
	if (ret < 0)
		return errno_linux_to_bsd(ret);
	if (type == LINUX_SOCK_DGRAM && optname == LOCAL_PEERCRED)
		return -EINVAL;

	ret = linux_socket_option(fd, LINUX_SO_ACCEPTCONN, &listening, sizeof(listening));
	if (ret >= 0)
		ret = linux_socket_option(fd, LINUX_SO_PEERCRED, &peer, sizeof(peer));
	if (ret < 0)
		return errno_linux_to_bsd(ret);
	// Linux reports a listener's own credentials, and pid 0 without a connection
	if (listening || peer.pid == 0)
		return -ENOTCONN;

	if (optname != LOCAL_PEERCRED)
		return local_peerpid_get(fd, peer.pid, optval, optlen);
	if (*optlen < 0)
		return -EINVAL;

	// The guest's ids of the peer; Linux's ids for a peer outside of this Darling instance.
	int32_t uid, gid;
	if (dserver_rpc_process_uidgid(peer.pid, &uid, &gid) != 0)
	{
		uid = peer.uid;
		gid = peer.gid;
	}

	struct xucred cred;
	memset(&cred, 0, sizeof(cred));
	cred.cr_version = XUCRED_VERSION;
	cred.cr_uid = uid;
	cred.cr_ngroups = 1;
	cred.cr_groups[0] = gid;

	if (optval == NULL)
	{
		*optlen = 0;
		return 0;
	}
	if (*optlen > (int)sizeof(cred))
		*optlen = sizeof(cred);
	memcpy(optval, &cred, *optlen);
	return 0;
}
