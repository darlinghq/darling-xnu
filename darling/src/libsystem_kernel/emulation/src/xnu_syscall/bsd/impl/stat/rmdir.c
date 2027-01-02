#include <darling/emulation/xnu_syscall/bsd/impl/stat/rmdir.h>

#include <sys/errno.h>
#include <string.h>

#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/common/bsdthread/per_thread_wd.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/other/mach/lkm.h>
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/appledouble.h>
#include <darling/emulation/xnu_syscall/bsd/helper/dot_name.h>

#define LINUX_AT_REMOVEDIR	0x200

long sys_rmdir(const char* path)
{
	int ret;
	struct vchroot_expand_args vc;

	if (!path)
		return -EFAULT;

	vc.flags = 0;
	vc.dfd = get_perthread_wd();
	
	strcpy(vc.path, path);

	ret = vchroot_expand(&vc);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	if (darling_last_component_dots(path) == 1)
		return darling_refuse_dot_name(vc.dfd, vc.path);

	// the AppleDouble file with the extended attributes of the directory goes with it
	APPLEDOUBLE_LOCKS(locks);
	int sidecar = appledouble_unlink_begin(vc.dfd, vc.path, &locks);

	ret = LINUX_SYSCALL(__NR_unlinkat, vc.dfd, vc.path, LINUX_AT_REMOVEDIR);
	if (ret == -LINUX_ENOTEMPTY && appledouble_remove_orphans(vc.dfd, vc.path))
		ret = LINUX_SYSCALL(__NR_unlinkat, vc.dfd, vc.path, LINUX_AT_REMOVEDIR);
	if (ret >= 0 && sidecar)
		appledouble_unlink_end(vc.dfd, vc.path, sidecar);

	if (ret < 0)
		return errno_linux_to_bsd(ret);

	return 0;
}
