#include <sys/errno.h>

#include <darling/emulation/xnu_syscall/bsd/helper/xattr/rsrc_fork.h>
#include <darling/emulation/other/mach/lkm.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/link.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/common/xsym.h>
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/appledouble.h>
#include <stdbool.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/host_platform.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/link_copy.h>
#include <stddef.h>

extern char* strcpy(char* dst, const char* src);

static int copy_for_link(int dfd, const char* path, int dfdlink, const char* link, int linux_flags)
{
	struct linux_stat st;
	int from, to, ret;

	from = LINUX_SYSCALL(__NR_openat, dfd, path, link_copy_source_flags(linux_flags));
	if (from < 0)
		return from;
	ret = LINUX_SYSCALL(__NR_fstat, from, &st);
	if (ret == 0 && (st.st_mode & 0170000) != 0100000)
		ret = -LINUX_EPERM;
	if (ret < 0) {
		LINUX_SYSCALL(__NR_close, from);
		return ret;
	}
	to = LINUX_SYSCALL(__NR_openat, dfdlink, link, LINUX_O_WRONLY | LINUX_O_CREAT | LINUX_O_EXCL | LINUX_O_CLOEXEC,
		link_copy_mode(st.st_mode));
	if (to < 0) {
		LINUX_SYSCALL(__NR_close, from);
		return to;
	}
	for (;;) {
		long n = LINUX_SYSCALL(__NR_sendfile, to, from, NULL, 1 << 20);
		if (n <= 0) {
			ret = n;
			break;
		}
	}
	LINUX_SYSCALL(__NR_close, from);
	LINUX_SYSCALL(__NR_close, to);
	if (ret < 0)
		LINUX_SYSCALL(__NR_unlinkat, dfdlink, link, 0);
	return ret;
}

/*
 * Path of `to` relative to the directory containing `from`; both are
 * absolute and normalized (as vchroot_expand() returns them).
 */
// the path of `to` seen from the directory of `from`; Example (#bybylang): fn relative(from, to) { k = common_dir(from, to); "../" * depth(from[k..]) + to[k..] }
static int relative_link_target(const char* from, const char* to, char* out, int outsize)
{
	int i = 0, common = 0, len = 0;

	while (from[i] != '\0' && from[i] == to[i])
	{
		if (from[i] == '/')
			common = i + 1;
		i++;
	}

	for (i = common; from[i] != '\0'; i++)
	{
		if (from[i] != '/')
			continue;
		if (len + 3 >= outsize)
			return -LINUX_ENAMETOOLONG;
		out[len++] = '.';
		out[len++] = '.';
		out[len++] = '/';
	}

	for (i = common; to[i] != '\0'; i++)
	{
		if (len + 1 >= outsize)
			return -LINUX_ENAMETOOLONG;
		out[len++] = to[i];
	}
	out[len] = '\0';
	return 0;
}

/*
 * QUIRK: on FAT and exFAT volumes, which cannot hold hard links, link() makes
 * a symbolic link (an XSym file, see xsym.c) to the existing file, so both
 * names reach the same data.  This is a Darling extension, not macOS behaviour:
 * macOS fails link() on these filesystems.  It lets archives with hard links
 * (Xcode .xip payloads) extract onto such disks without copying data.
 * Not a documented API behaviour; the XSym format itself is public (see the
 * reference in xsym.c).  Affects only volumes whose statfs type is exFAT or
 * MS-DOS, and only the path where the host refuses linkat() with EPERM or
 * EOPNOTSUPP.  Test: tests/exfat-links.sh, the "hard link" checks ("hard link
 * is created", "hard link reads the file", "writes through it reach the file",
 * "hard link in another directory").
 */
// a hard link becomes a symbolic link to the file; Example (#bybylang): fn hard_link(old, new) { check old is not dir; xsym.create(new, relative(new, old)) }
static int link_as_xsym(const char* existing, const char* new_path)
{
	struct linux_stat st;
	char target[XSYM_TARGET_MAX + 1];
	int ret;

#ifdef __NR_newfstatat
	ret = LINUX_SYSCALL(__NR_newfstatat, LINUX_AT_FDCWD, existing, &st, LINUX_AT_SYMLINK_NOFOLLOW);
#else
	ret = LINUX_SYSCALL(__NR_fstatat64, LINUX_AT_FDCWD, existing, &st, LINUX_AT_SYMLINK_NOFOLLOW);
#endif
	if (ret < 0)
		return ret;
	if ((st.st_mode & 0170000) == 0040000)
		return -LINUX_EPERM;

	ret = relative_link_target(new_path, existing, target, sizeof(target));
	if (ret < 0)
		return ret;

	return xsym_create(LINUX_AT_FDCWD, new_path, target);
}

long sys_linkat(int fd, const char* path, int fdlink, const char* link, int flag)
{
	int ret;
	struct vchroot_expand_args vc, vc2;
	int linux_flags;

	vc.flags = (flag & BSD_AT_SYMLINK_FOLLOW) ? VCHROOT_FOLLOW : 0;
	vc.flags |= atflags_bsd_to_vchroot(flag); // as XNU, for the source path only
	vc.dfd = atfd(fd);

	strcpy(vc.path, path);

	vc2.flags = 0;
	vc2.dfd = atfd(fdlink);

	strcpy(vc2.path, link);

	ret = vchroot_expand(&vc);
	if (ret < 0)
	{
		if (ret == -LINUX_ENOTDIR)
		{
			long fork = rsrc_fork_refused(atfd(fd), path);
			if (fork == RSRC_NOT_FORK)
				fork = rsrc_fork_refused(atfd(fdlink), link);
			if (fork != RSRC_NOT_FORK)
				return fork;
		}
		return errno_vchroot_to_bsd(ret);
	}
	vchroot_rebase_beneath(&vc);

	ret = vchroot_expand(&vc2);
	if (ret < 0)
	{
		if (ret == -LINUX_ENOTDIR)
		{
			long fork = rsrc_fork_refused(atfd(fd), path);
			if (fork == RSRC_NOT_FORK)
				fork = rsrc_fork_refused(atfd(fdlink), link);
			if (fork != RSRC_NOT_FORK)
				return fork;
		}
		return errno_linux_to_bsd(ret);
	}

	// Linux linkat() rejects AT_SYMLINK_NOFOLLOW; the lookup has dealt with NOFOLLOW_ANY
	linux_flags = atflags_bsd_to_linux(flag & ~BSD_AT_SYMLINK_NOFOLLOW_ANY);
	if (linux_flags == LINUX_AT_INVALID)
		return -EINVAL;

	ret = LINUX_SYSCALL(__NR_linkat, vc.dfd, vc.path, vc2.dfd, vc2.path, linux_flags);
	if (ret == -LINUX_ENOTDIR)
	{
		long fork = rsrc_fork_refused(atfd(fd), path);
		if (fork == RSRC_NOT_FORK)
			fork = rsrc_fork_refused(atfd(fdlink), link);
		if (fork != RSRC_NOT_FORK)
			return fork;
	}
	if (ret == -LINUX_EPERM || ret == -LINUX_EOPNOTSUPP)
	{
		int xret = link_as_xsym(vc.path, vc2.path);
		if (xret != -LINUX_EOPNOTSUPP)
			ret = xret;
	}
	/* QUIRK: on Android a hard link the host's SELinux policy refuses
	 * (EACCES/EPERM, for an application's own data) becomes a copy of the
	 * regular file: both names then have the same contents, which is what
	 * callers that link to keep a backup need (dpkg does). A name that is
	 * taken stays the link's own EEXIST; any other failure reports the
	 * original refusal. Evidence: contributor observation on Android, in line
	 * with Android's documented SELinux app-data policy (tier 2, not
	 * reproduced by us). The copy is not a link: later writes to one name do
	 * not show in the other, which is a deliberate deviation from link(2).
	 * Only active when host_platform_is_android(); on other hosts the host
	 * kernel's result is returned unchanged.
	 * Test: linkat-hardlink.c (pins that a normal host still gets a real
	 * hard link; the Android branch cannot be exercised off Android). */
	if ((ret == -LINUX_EACCES || ret == -LINUX_EPERM) && host_platform_is_android()) {
		int copied = copy_for_link(vc.dfd, vc.path, vc2.dfd, vc2.path, linux_flags);
		/* A name that is taken is the link's own error; otherwise report the refusal. */
		if (copied == 0 || copied == -LINUX_EEXIST)
			ret = copied;
	}
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);
	else
		appledouble_linked(vc.dfd, vc.path, vc2.dfd, vc2.path);

	return ret;
}
