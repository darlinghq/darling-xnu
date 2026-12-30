#include <darling/emulation/xnu_syscall/bsd/impl/network/getsockopt.h>

#include <sys/socket.h>
#include <sys/sys_domain.h>
#include <sys/un.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/kernel_control.h>
#include <stddef.h>
#include <sys/errno.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/conversion/network/getsockopt.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/duct.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/local_peercred.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/nosigpipe.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/sockopt_extra.h>
#include <darling/emulation/xnu_syscall/bsd/impl/time/gettimeofday.h>

extern void* memcpy(void*, const void*, __SIZE_TYPE__);

#define LINUX_FIONREAD 0x541B
#define LINUX_TIOCOUTQ 0x5411

long sys_getsockopt(int fd, int level, int optname, void* optval, int* optlen)
{
	int ret, linux_level, linux_optname;

	if (level == SYSPROTO_CONTROL) {
		ret = kernel_control_getsockopt(fd, optname, optval, optlen);
		if (ret != -ENOTTY)
			return ret;
	}

	if (level == BSD_SOL_SOCKET && optname == BSD_SO_NOSIGPIPE)
	{
		int type, value, len = sizeof(type);

		ret = sys_getsockopt(fd, BSD_SOL_SOCKET, BSD_SO_TYPE, &type, &len);
		if (ret < 0)
			return ret;
		if (!optval || !optlen)
			return -EFAULT;

		// A shorter buffer gets the leading bytes, as for any int option.
		value = nosigpipe_get(fd);
		if (*optlen > (int)sizeof(value))
			*optlen = sizeof(value);
		else if (*optlen < 0)
			return -EINVAL;
		memcpy(optval, &value, *optlen);
		return 0;
	}

	// SO_NREAD: the bytes waiting to be read (for a datagram socket, the size
	// of the first datagram); SO_NWRITE: the bytes still in the send buffer.
	// Linux answers both with ioctls, FIONREAD (SIOCINQ) and TIOCOUTQ (SIOCOUTQ),
	// with the same meaning.
	// Test: darling/tests/so-nread.c
	if (level == BSD_SOL_SOCKET && (optname == BSD_SO_NREAD || optname == BSD_SO_NWRITE))
	{
		int type, value = 0, len = sizeof(type);

		ret = sys_getsockopt(fd, BSD_SOL_SOCKET, BSD_SO_TYPE, &type, &len);
		if (ret < 0)
			return ret;
		if (!optval || !optlen)
			return -EFAULT;
		if (*optlen < 0)
			return -EINVAL;

		ret = LINUX_SYSCALL(__NR_ioctl, fd, optname == BSD_SO_NREAD ? LINUX_FIONREAD : LINUX_TIOCOUTQ, &value);
		if (ret < 0)
			return errno_linux_to_bsd(ret);
		if (*optlen > (int)sizeof(value))
			*optlen = sizeof(value);
		memcpy(optval, &value, *optlen);
		return 0;
	}

	// bind() made this IPv6 socket IPv6-only underneath, after an IPv4 bind took the port
	// (see bind.c). Darwin still answers IPV6_V6ONLY = 0, so do we.
	if (level == XNU_IPPROTO_IPV6 && optname == BSD_IPV6_V6ONLY && sockopt_extra_v6only_hidden(fd))
	{
		int zero = 0;
		if (!optval || !optlen || *optlen < 0)
			return -EINVAL;
		if (*optlen > (int)sizeof(zero))
			*optlen = sizeof(zero);
		memcpy(optval, &zero, *optlen);
		return 0;
	}

	if ((level == XNU_IPPROTO_IP && optname == BSD_IP_DONTFRAG) ||
		(level == XNU_IPPROTO_IPV6 && optname == BSD_IPV6_DONTFRAG))
		return sockopt_extra_get_dontfrag(fd, level, optval, optlen);

	// XNU keeps these options itself; Linux has no equivalent with the same numbering or scale.
	if (level == BSD_SOL_SOCKET && (optname == BSD_SO_TRAFFIC_CLASS ||
		optname == BSD_SO_RECV_TRAFFIC_CLASS || optname == BSD_SO_NET_SERVICE_TYPE))
		return sockopt_extra_get_tc(fd, optname, optval, optlen);
	if ((level == BSD_SOL_SOCKET && optname == BSD_SO_RECV_ANYIF) ||
		(level == 0 && (optname == BSD_IP_RECVIF || optname == BSD_IP_RECVDSTADDR_OPT)))
		return sockopt_extra_get_flag(fd, level, optname, optval, optlen);

	if (level == XNU_IPPROTO_TCP && optname == BSD_TCP_CONNECTION_INFO)
		return sockopt_extra_get_tcp_connection_info(fd, optval, optlen);

	linux_level = level;
	linux_optname = optname;

	// LOCAL_PEERCRED (level SOL_LOCAL) and IP_OPTIONS (level IPPROTO_IP) are the same numbers;
	// the socket's domain tells which one is meant.
	if (level == XNU_IPPROTO_IP && optname == LOCAL_PEERCRED)
	{
		ret = local_peercred_get(fd, optname, optval, optlen);
		if (ret != LOCAL_PEERCRED_NOT_LOCAL)
			return ret;
		linux_optname = LINUX_IP_OPTIONS;
	}
	else
	{
		ret = sockopt_bsd_to_linux(&linux_level, &linux_optname, NULL, optval);

		if (ret != 0 || !linux_optname)
			return ret;
	}

#ifdef __NR_socketcall
	ret = LINUX_SOCKETCALL(LINUX_SYS_GETSOCKOPT, fd, linux_level, linux_optname, optval, optlen, 0);
#else
	ret = LINUX_SYSCALL(__NR_getsockopt, fd, linux_level, linux_optname,
			optval, optlen);
#endif

	// LOCAL_PEERPID, LOCAL_PEEREPID and LOCAL_PEERTOKEN are the same numbers as IP_HDRINCL, IP_TOS and IP_RECVRETOPTS, which
	// Linux refuses for a local socket
	if (ret == -LINUX_EOPNOTSUPP && level == SOL_LOCAL &&
		(optname == LOCAL_PEERPID || optname == LOCAL_PEEREPID || optname == LOCAL_PEERTOKEN))
	{
		int local = local_peercred_get(fd, optname, optval, optlen);
		if (local != LOCAL_PEERCRED_NOT_LOCAL)
			return local;
	}

	if (ret < 0)
		ret = errno_linux_to_bsd(ret);
	else
	{
		if (level == BSD_SOL_SOCKET)
		{
			if (optname == BSD_SO_TYPE && optval && optlen && *optlen == sizeof(int) &&
				*(int *)optval == SOCK_SEQPACKET) {
				uint32_t unit;
				if (kernel_control_query(fd, &unit) == 0)
					*(int *)optval = SOCK_DGRAM;
			}
			else if (optname == BSD_SO_LINGER_TICKS)
			{
				struct xnu_linger* l = (struct xnu_linger*) optval;
				l->l_linger *= LINGER_TICKS_PER_SEC;
			}
			else if (optname == BSD_SO_ERROR)
			{
				int* err = (int*) optval;
				if (err && *err)
					*err = errno_linux_to_bsd(*err);
			}
			else if ((optname == BSD_SO_RCVTIMEO || optname == BSD_SO_SNDTIMEO)
					&& optval && optlen && *optlen >= (int)sizeof(struct linux_timeval))
			{
				// Linux returns a timeval with a long tv_usec; Darwin's is
				// 32 bits followed by padding. The layouts only differ on
				// big-endian (PPC), but convert both timeouts the same way.
				struct linux_timeval ltv = *((struct linux_timeval*) optval);
				struct bsd_timeval* btv = (struct bsd_timeval*) optval;
				btv->tv_sec = ltv.tv_sec;
				btv->tv_usec = ltv.tv_usec;
			}
		}
	}

	return ret;
}
