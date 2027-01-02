#include <darling/emulation/xnu_syscall/bsd/helper/xattr/rsrc_fork.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/renameat.h>

#include <sys/errno.h>

#include <darling/emulation/other/mach/lkm.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/xnu_syscall/bsd/helper/stat/id_paths.h>
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/appledouble.h>
#include <darling/emulation/xnu_syscall/bsd/helper/dot_name.h>

extern char* strcpy(char* dst, const char* src);

long sys_renameat(int oldfd, const char* oldpath, int newfd, const char* newpath)
{
	int ret;
	struct vchroot_expand_args vc, vc2;

	vc.flags = 0;
	vc.dfd = atfd(oldfd);
	
	strcpy(vc.path, oldpath);

	vc2.flags = 0;
	vc2.dfd = atfd(newfd);

	strcpy(vc2.path, newpath);

	ret = vchroot_expand(&vc);
	if (ret < 0)
	{
		if (ret == -LINUX_ENOTDIR)
		{
			long fork = rsrc_fork_refused(atfd(oldfd), oldpath);
			if (fork == RSRC_NOT_FORK)
				fork = rsrc_fork_refused(atfd(newfd), newpath);
			if (fork != RSRC_NOT_FORK)
				return fork;
		}
		return errno_linux_to_bsd(ret);
	}
	ret = vchroot_expand(&vc2);
	if (ret < 0)
	{
		if (ret == -LINUX_ENOTDIR)
		{
			long fork = rsrc_fork_refused(atfd(oldfd), oldpath);
			if (fork == RSRC_NOT_FORK)
				fork = rsrc_fork_refused(atfd(newfd), newpath);
			if (fork != RSRC_NOT_FORK)
				return fork;
		}
		return errno_linux_to_bsd(ret);
	}

	if (darling_last_component_dots(oldpath))
		return darling_refuse_dot_name(vc.dfd, vc.path);
	if (darling_last_component_dots(newpath))
		return darling_refuse_dot_name(vc2.dfd, vc2.path);

	APPLEDOUBLE_LOCKS(locks);
	int sidecars = appledouble_rename_begin(vc.dfd, vc.path, vc2.dfd, vc2.path, &locks);

	ret = LINUX_SYSCALL(__NR_renameat, vc.dfd, vc.path, vc2.dfd, vc2.path);
	// a directory that looks empty to the guest can be replaced
	if (ret == -LINUX_ENOTEMPTY && appledouble_remove_orphans(vc2.dfd, vc2.path))
		ret = LINUX_SYSCALL(__NR_renameat, vc.dfd, vc.path, vc2.dfd, vc2.path);
	if (ret == -LINUX_ENOTDIR)
	{
		long fork = rsrc_fork_refused(atfd(oldfd), oldpath);
		if (fork == RSRC_NOT_FORK)
			fork = rsrc_fork_refused(atfd(newfd), newpath);
		if (fork != RSRC_NOT_FORK)
			return fork;
	}

	if (ret < 0)
		return errno_linux_to_bsd(ret);

	// the AppleDouble file with the extended attributes of the file is renamed with it
	appledouble_rename_end(vc.dfd, vc.path, vc2.dfd, vc2.path, sidecars, 0, &locks);
	darling_id_paths_renamed(vc.path, vc2.path);

	return 0;
}
