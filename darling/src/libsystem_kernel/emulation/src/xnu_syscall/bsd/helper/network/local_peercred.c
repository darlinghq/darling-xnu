/* Copyright (C) 2026 Lubos Dolezel */
#include <darling/emulation/xnu_syscall/bsd/helper/network/local_peercred.h>

#include <stddef.h>
#include <stdint.h>
#include <mach/mach_init.h>
#include <mach/mach_traps.h>
#include <mach/task_info.h>
#include <sys/errno.h>
#include <sys/poll.h>
#include <sys/ucred.h>
#include <sys/un.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/network/getsockopt.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

#include <darlingserver/rpc.h>

extern void* memcpy(void*, const void*, __SIZE_TYPE__);
extern void* memset(void*, int, __SIZE_TYPE__);
extern kern_return_t task_info(task_name_t task, task_flavor_t flavor, task_info_t info, mach_msg_type_number_t* count);
extern kern_return_t mach_port_deallocate(ipc_space_t task, mach_port_name_t name);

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

// LOCAL_PEERTOKEN: the audit token of the peer's task as darlingserver holds it. `pid` alone could name another process by
// now, or after the look-up, so the peer's pidfd has to show after it that the peer still exists: until a process is reaped,
// its pid is not used again. macOS fails with EINVAL as well if the process is gone.
// Test: darling/tests/local-peertoken.c
static long local_peertoken_get(int fd, int pid, audit_token_t* token)
{
	int pidfd = -1;
	long ret = linux_socket_option(fd, LINUX_SO_PEERPIDFD, &pidfd, sizeof(pidfd));
	if (ret == -LINUX_ENOPROTOOPT || ret == -LINUX_EMFILE || ret == -LINUX_ENFILE) // no such option before Linux 6.5
		return errno_linux_to_bsd(ret);
	if (ret < 0)
		return -EINVAL;

	mach_port_name_t task;
	mach_msg_type_number_t count = TASK_AUDIT_TOKEN_COUNT;
	kern_return_t kr = task_name_for_pid(mach_task_self(), pid, &task);
	if (kr == KERN_SUCCESS)
	{
		kr = task_info(task, TASK_AUDIT_TOKEN, (task_info_t)token, &count);
		mach_port_deallocate(mach_task_self(), task);
	}

	ret = LINUX_SYSCALL(__NR_pidfd_send_signal, pidfd, 0, NULL, 0);
	LINUX_SYSCALL(__NR_close, pidfd);
	// EPERM: it exists, but is another user's
	return (kr == KERN_SUCCESS && (ret == 0 || ret == -LINUX_EPERM)) ? 0 : -EINVAL;
}

// LOCAL_PEERPID and LOCAL_PEEREPID (the same here: a socket cannot be used on behalf of another process, SO_DELEGATED).
// Linux names the process that connected, listened or called socketpair(), in the caller's PID namespace, which is the
// guest's. macOS names the last process that used the peer's end; Linux does not record that.
// Test: darling/tests/local-peerpid.c
static long local_peerpid_get(int fd, int optname, int pid, void* optval, int* optlen)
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

	audit_token_t token;
	const void* value = &pid;
	unsigned int size = sizeof(pid);
	if (optname == LOCAL_PEERTOKEN)
	{
		ret = local_peertoken_get(fd, pid, &token);
		if (ret < 0)
			return ret;
		value = &token;
		size = sizeof(token);
	}

	if (optval == NULL)
	{
		*optlen = 0;
		return 0;
	}
	// macOS takes a negative length for a large one
	if ((unsigned int)*optlen > size)
		*optlen = size;
	memcpy(optval, value, *optlen);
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
		return local_peerpid_get(fd, optname, peer.pid, optval, optlen);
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
