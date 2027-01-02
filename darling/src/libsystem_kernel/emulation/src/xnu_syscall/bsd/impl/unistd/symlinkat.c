#include <darling/emulation/xnu_syscall/bsd/impl/unistd/symlinkat.h>

#include <sys/errno.h>

#include <darling/emulation/other/mach/lkm.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/common/bsdthread/per_thread_wd.h>
#include <darling/emulation/common/xsym.h>
#include <darling/emulation/conversion/duct_errno.h>

long sys_symlinkat(const char* path, int fd, const char* link)
{
	int ret;
	struct vchroot_expand_args vc;

	vc.flags = 0;
	vc.dfd = atfd(fd);
	
	strcpy(vc.path, link);

	ret = vchroot_expand(&vc);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	ret = LINUX_SYSCALL(__NR_symlinkat, path, vc.dfd, vc.path);
	if (ret == -LINUX_EPERM || ret == -LINUX_EOPNOTSUPP)
	{
		// FAT and exFAT have no symbolic links: store it as an XSym file
		int xret = xsym_create(vc.dfd, vc.path, path);
		if (xret != -LINUX_EOPNOTSUPP)
			ret = xret;
	}
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);

	return ret;
}
