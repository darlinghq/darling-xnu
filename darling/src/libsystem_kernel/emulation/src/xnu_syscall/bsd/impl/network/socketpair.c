#include <darling/emulation/xnu_syscall/bsd/impl/network/socketpair.h>

#include <sys/socket.h>
#include <sys/errno.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/network/duct.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/duct.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/nofile_limit.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/nosigpipe.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>

long sys_socketpair(int domain, int type, int protocol, int sv[2])
{
	int ret;
	int linux_domain;

	switch (domain)
	{
		case PF_LOCAL:
			linux_domain = LINUX_PF_LOCAL; break;
		case PF_INET:
			linux_domain = LINUX_PF_INET; break;
		case PF_IPX:
			linux_domain = LINUX_PF_IPX; break;
		case PF_INET6:
			linux_domain = LINUX_PF_INET6; break;
		default:
			return -EINVAL;
	}

#ifdef __NR_socketcall
	ret = LINUX_SOCKETCALL(LINUX_SYS_SOCKETPAIR, linux_domain, type, protocol, sv);
#else
	ret = LINUX_SYSCALL(__NR_socketpair, linux_domain, type, protocol, sv);
#endif

	if (ret >= 0) {
		// the kernel stored the two descriptors in its byte order
		sv[0] = (int) linux_le32(sv[0]);
		sv[1] = (int) linux_le32(sv[1]);
	}

	if (ret < 0)
		ret = errno_linux_to_bsd(ret);
	else if (nofile_limit_exceeded(sv[0]) || nofile_limit_exceeded(sv[1])) {
		close_internal(sv[0]);
		close_internal(sv[1]);
		ret = -EMFILE;
	}
	else {
		nosigpipe_created(sv[0]);
		nosigpipe_created(sv[1]);
	}

	return ret;
}
