#include <darling/emulation/xnu_syscall/bsd/helper/xattr/rsrc_fork.h>
#include <darling/emulation/xnu_syscall/bsd/impl/stat/lstat.h>

#include <sys/errno.h>

#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/xnu_syscall/bsd/helper/stat/birthtime.h>
#include <darling/emulation/xnu_syscall/bsd/helper/stat/id_paths.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/bsdflags.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/other/mach/lkm.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/common/bsdthread/per_thread_wd.h>
#include <darling/emulation/common/xsym.h>

long sys_lstat(const char* path, struct stat* stat)
{
	int ret;
	struct linux_stat lstat;
	struct vchroot_expand_args vc;

	if (!path)
		return -EFAULT;

	vc.flags = 0;
	vc.dfd = get_perthread_wd();
	
	strcpy(vc.path, path);

	ret = vchroot_expand(&vc);
	if (ret < 0 && ret != -LINUX_ENOTDIR)
		return errno_linux_to_bsd(ret);
	int expanded = ret;

	if (expanded >= 0)
	{
	#if defined(__NR_lstat64)
		ret = LINUX_SYSCALL(__NR_lstat64, vc.path, &lstat);
	#elif defined(__NR_lstat)
		ret = LINUX_SYSCALL(__NR_lstat, vc.path, &lstat);
	#else
		#if defined(__NR_newfstatat)
			ret = LINUX_SYSCALL(__NR_newfstatat, LINUX_AT_FDCWD, vc.path, &lstat, LINUX_AT_SYMLINK_NOFOLLOW);
		#else
			ret = LINUX_SYSCALL(__NR_fstatat64, LINUX_AT_FDCWD, vc.path, &lstat, LINUX_AT_SYMLINK_NOFOLLOW);
		#endif
	#endif
	}
	else
		ret = expanded;

	if (ret == -LINUX_ENOTDIR)
	{
		long fork = rsrc_fork_stat(get_perthread_wd(), path, &lstat, 1);
		if (fork == 0)
			ret = 0;
		else if (fork != RSRC_NOT_FORK)
			return fork;
	}

	if (ret < 0)
		return errno_linux_to_bsd(ret);

	xsym_stat_fixup(LINUX_AT_FDCWD, vc.path, &lstat);
	stat_linux_to_bsd(&lstat, stat);
	darling_id_paths_note(lstat.st_dev, lstat.st_ino, vc.path);
#if defined(__aarch64__) || defined(__arm64__)
	struct darling_birthtime birth;
	darling_birthtime_at(LINUX_AT_FDCWD, vc.path, LINUX_AT_SYMLINK_NOFOLLOW, &birth);
	stat_set_birthtime64(stat, birth.seconds, birth.nanoseconds);
#endif
	if (darling_bsdflags_applies(lstat.st_mode))
		stat_set_flags(stat, darling_bsdflags_get_at(vc.dfd, vc.path, 1));

	return 0;
}

long sys_lstat64(const char* path, darling_stat64_t* stat)
{
	int ret;
	struct linux_stat lstat;
	struct vchroot_expand_args vc;

	if (!path)
		return -EFAULT;

	vc.flags = 0;
	vc.dfd = get_perthread_wd();
	
	strcpy(vc.path, path);

	ret = vchroot_expand(&vc);
	if (ret < 0 && ret != -LINUX_ENOTDIR)
		return errno_linux_to_bsd(ret);
	int expanded = ret;

	if (expanded >= 0)
	{
	#if defined(__NR_lstat64)
		ret = LINUX_SYSCALL(__NR_lstat64, vc.path, &lstat);
	#elif defined(__NR_lstat)
		ret = LINUX_SYSCALL(__NR_lstat, vc.path, &lstat);
	#else
		#if defined(__NR_newfstatat)
			ret = LINUX_SYSCALL(__NR_newfstatat, LINUX_AT_FDCWD, vc.path, &lstat, LINUX_AT_SYMLINK_NOFOLLOW);
		#else
			ret = LINUX_SYSCALL(__NR_fstatat64, LINUX_AT_FDCWD, vc.path, &lstat, LINUX_AT_SYMLINK_NOFOLLOW);
		#endif
	#endif
	}
	else
		ret = expanded;

	if (ret == -LINUX_ENOTDIR)
	{
		long fork = rsrc_fork_stat(get_perthread_wd(), path, &lstat, 1);
		if (fork == 0)
			ret = 0;
		else if (fork != RSRC_NOT_FORK)
			return fork;
	}

	if (ret < 0)
		return errno_linux_to_bsd(ret);

	xsym_stat_fixup(LINUX_AT_FDCWD, vc.path, &lstat);
	stat_linux_to_bsd64(&lstat, stat);
	darling_id_paths_note(lstat.st_dev, lstat.st_ino, vc.path);
	struct darling_birthtime birth;
	darling_birthtime_at(LINUX_AT_FDCWD, vc.path, LINUX_AT_SYMLINK_NOFOLLOW, &birth);
	stat_set_birthtime64(stat, birth.seconds, birth.nanoseconds);
	if (darling_bsdflags_applies(lstat.st_mode))
		stat_set_flags64(stat, darling_bsdflags_get_at(vc.dfd, vc.path, 1));

	return 0;
}
