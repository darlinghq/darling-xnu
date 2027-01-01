#include <darling/emulation/xnu_syscall/bsd/impl/unistd/fchmod_extended.h>

#include <sys/types.h>
#include <sys/kauth.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

long sys_fchmod_extended(int fd, int uid, int gid, int mode, void* xsec)
{
	int ret;

	// fchmodx_np() passes these values for everything the caller did not set, for example with only an ACL.
	// The owner first: Linux fchown() clears set-ID bits, which the mode may set.
	if (uid != KAUTH_UID_NONE || gid != KAUTH_GID_NONE) {
		if (uid == KAUTH_UID_NONE)
			uid = -1;
		if (gid == KAUTH_GID_NONE)
			gid = -1;

		// fchown() on 32-bit architectures is the 16-bit ID call
	#if defined(__NR_fchown32)
		ret = LINUX_SYSCALL(__NR_fchown32, fd, uid, gid);
	#else
		ret = LINUX_SYSCALL(__NR_fchown, fd, uid, gid);
	#endif
		if (ret < 0)
			return errno_linux_to_bsd(ret);
	}

	if (mode != -1) {
		ret = LINUX_SYSCALL2(__NR_fchmod, fd, mode);
		if (ret < 0)
			return errno_linux_to_bsd(ret);
	} else if (uid == KAUTH_UID_NONE && gid == KAUTH_GID_NONE) {
		// nothing to change: still fail for a bad descriptor
		ret = LINUX_SYSCALL(__NR_fcntl, fd, 1 /* F_GETFD */);
		if (ret < 0)
			return errno_linux_to_bsd(ret);
	}

	return 0;
}
