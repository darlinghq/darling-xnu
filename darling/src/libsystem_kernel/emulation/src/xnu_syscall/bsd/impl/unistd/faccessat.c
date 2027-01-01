#include <darling/emulation/xnu_syscall/bsd/helper/xattr/rsrc_fork.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/faccessat.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/access_extended.h>

#include <sys/errno.h>

#include <darling/emulation/other/mach/lkm.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>

extern char* strcpy(char* dst, const char* src);

// every right of <sys/unistd.h>'s _ACCESS_EXTENDED_MASK, _READ_OK (1 << 9) to _CHOWN_OK (1 << 21)
#define BSD_ACCESS_EXTENDED_MASK 0x3ffe00

long sys_faccessat(int fd, const char* filename, int amode, int flag)
{
	int ret;

	struct vchroot_expand_args vc;
	int linux_flags = 0;

	if (flag & ~(BSD_AT_SYMLINK_NOFOLLOW | BSD_AT_EACCESS | BSD_AT_SYMLINK_NOFOLLOW_ANY |
		BSD_AT_RESOLVE_BENEATH))
		return -EINVAL;

	// XNU reports a bad path pointer as EFAULT (Darwin's libsystem calls access(NULL, 0))
	if (filename == 0)
		return -EFAULT;

	if (amode & BSD_ACCESS_EXTENDED_MASK)
		return sys_faccessat_rights(fd, filename, amode, flag);
	// XNU ignores other bits, Linux refuses them
	amode &= 7;

	vc.flags = (flag & (BSD_AT_SYMLINK_NOFOLLOW | BSD_AT_SYMLINK_NOFOLLOW_ANY)) ? 0 : VCHROOT_FOLLOW;
	vc.flags |= atflags_bsd_to_vchroot(flag);
	vc.dfd = atfd(fd);

	strcpy(vc.path, filename);

	ret = vchroot_expand(&vc);
	if (ret < 0)
	{
		if (ret == -LINUX_ENOTDIR)
		{
			long fork = rsrc_fork_access(atfd(fd), filename, amode);
			if (fork != RSRC_NOT_FORK)
				return fork;
		}
		return errno_vchroot_to_bsd(ret);
	}
	vchroot_rebase_beneath(&vc);

	if (flag & (BSD_AT_SYMLINK_NOFOLLOW | BSD_AT_SYMLINK_NOFOLLOW_ANY))
		linux_flags |= LINUX_AT_SYMLINK_NOFOLLOW;
	// With or without BSD_AT_EACCESS: a guest process has one user ID, and only the effective capabilities follow it.
	// The plain Linux call judges real user 0 by the permitted ones.
	linux_flags |= LINUX_AT_EACCESS;

	// The original Linux faccessat accepts three arguments and ignores flags.
	ret = LINUX_SYSCALL(__NR_faccessat2, vc.dfd, vc.path, amode, linux_flags);

	// Without faccessat2 (Linux before 5.8, or a seccomp filter) the plain call has to do. NOFOLLOW_ANY still works:
	// the lookup has refused every link but a final one, which grants any access itself.
	if (ret == -LINUX_ENOSYS || ret == -LINUX_EPERM)
	{
		char link;
		if (!(linux_flags & LINUX_AT_SYMLINK_NOFOLLOW))
			ret = LINUX_SYSCALL(__NR_faccessat, vc.dfd, vc.path, amode);
		else if (!(flag & BSD_AT_SYMLINK_NOFOLLOW_ANY))
			; // a final link cannot be judged itself
		else if (LINUX_SYSCALL(__NR_readlinkat, vc.dfd, vc.path, &link, 1) > 0)
			ret = 0;
		else
			ret = LINUX_SYSCALL(__NR_faccessat, vc.dfd, vc.path, amode);
	}

	if (ret == -LINUX_ENOTDIR)
	{
		long fork = rsrc_fork_access(atfd(fd), filename, amode);
		if (fork != RSRC_NOT_FORK)
			return fork;
	}
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);

	return ret;
}
