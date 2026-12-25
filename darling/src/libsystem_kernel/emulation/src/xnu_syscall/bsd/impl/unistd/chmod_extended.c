#include <darling/emulation/xnu_syscall/bsd/impl/unistd/chmod_extended.h>

#include <sys/types.h>
#include <sys/kauth.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/common/bsdthread/per_thread_wd.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>

long sys_chmod_extended(const char* path, int uid, int gid, int mode, void* xsec)
{
	int ret;

	struct vchroot_expand_args vc;
	vc.flags = VCHROOT_FOLLOW;
	vc.dfd = get_perthread_wd();

	strcpy(vc.path, path);
	ret = vchroot_expand(&vc);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	// chmodx_np() passes these values for everything the caller did not set, for example with only an ACL
	int set_owner = uid != KAUTH_UID_NONE || gid != KAUTH_GID_NONE;
	if (mode == -1 && !set_owner) {
		ret = LINUX_SYSCALL(__NR_faccessat, LINUX_AT_FDCWD, vc.path, 0, 0);
		return ret < 0 ? errno_linux_to_bsd(ret) : 0;
	}

	// The owner first: Linux chown() clears set-ID bits, which the mode may set
	if (set_owner) {
		if (uid == KAUTH_UID_NONE)
			uid = -1;
		if (gid == KAUTH_GID_NONE)
			gid = -1;

	#if defined(__NR_chown)
		ret = LINUX_SYSCALL(__NR_chown, vc.path, uid, gid);
	#else
		ret = LINUX_SYSCALL(__NR_fchownat, LINUX_AT_FDCWD, vc.path, uid, gid, 0);
	#endif
		if (ret < 0)
			return errno_linux_to_bsd(ret);
	}

	if (mode != -1) {
	#if defined(__NR_chmod)
		ret = LINUX_SYSCALL(__NR_chmod, vc.path, mode);
	#else
		ret = LINUX_SYSCALL(__NR_fchmodat, LINUX_AT_FDCWD, vc.path, mode, 0);
	#endif
		if (ret < 0)
			return errno_linux_to_bsd(ret);
	}
	return 0;
}
