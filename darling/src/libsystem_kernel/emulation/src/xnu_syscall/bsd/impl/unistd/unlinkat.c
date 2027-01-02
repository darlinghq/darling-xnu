#include <darling/emulation/xnu_syscall/bsd/helper/xattr/rsrc_fork.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/unlinkat.h>

#include <sys/errno.h>

#include <darling/emulation/other/mach/lkm.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/appledouble.h>
#include <darling/emulation/xnu_syscall/bsd/helper/dot_name.h>


extern char* strcpy(char* dst, const char* src);

long sys_unlinkat(int fd, const char* path, int flag)
{
	int ret;
	struct vchroot_expand_args vc;
	int linux_flags;

	vc.flags = atflags_bsd_to_vchroot(flag);
	vc.dfd = atfd(fd);
	
	strcpy(vc.path, path);

	ret = vchroot_expand(&vc);
	if (ret < 0)
	{
		if (ret == -LINUX_ENOTDIR)
		{
			long fork = rsrc_fork_unlink(atfd(fd), path);
			if (fork != RSRC_NOT_FORK)
				return fork;
		}
		return errno_vchroot_to_bsd(ret);
	}
	vchroot_rebase_beneath(&vc);

	// Linux unlinkat() rejects AT_SYMLINK_NOFOLLOW; the lookup has dealt with NOFOLLOW_ANY
	linux_flags = atflags_bsd_to_linux(flag & ~BSD_AT_SYMLINK_NOFOLLOW_ANY);
	if (linux_flags == LINUX_AT_INVALID)
		return -EINVAL;

	if ((linux_flags & LINUX_AT_REMOVEDIR) && darling_last_component_dots(path) == 1)
		return darling_refuse_dot_name(vc.dfd, vc.path);

	// the AppleDouble file with the extended attributes of the file goes with it
	APPLEDOUBLE_LOCKS(locks);
	int sidecar = appledouble_unlink_begin(vc.dfd, vc.path, &locks);

	ret = LINUX_SYSCALL(__NR_unlinkat, vc.dfd, vc.path, linux_flags);
	if (ret == -LINUX_ENOTDIR)
	{
		long fork = rsrc_fork_unlink(atfd(fd), path);
		if (fork != RSRC_NOT_FORK)
			return fork;
	}
	if (ret == -LINUX_ENOTEMPTY && (linux_flags & LINUX_AT_REMOVEDIR) && appledouble_remove_orphans(vc.dfd, vc.path))
		ret = LINUX_SYSCALL(__NR_unlinkat, vc.dfd, vc.path, linux_flags);
	if (ret >= 0 && sidecar)
		appledouble_unlink_end(vc.dfd, vc.path, sidecar);
	// Linux refuses unlink() of a directory with EISDIR; macOS reports EPERM (POSIX allows either), also on
	// APFS (observed on macOS 26.7.3 with unlink(2) of a directory, the same program as tests/unlink-directory.c).
	if (ret == -LINUX_EISDIR && !(linux_flags & LINUX_AT_REMOVEDIR))
		return -EPERM;
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);

	return ret;
}
