#include <darling/emulation/xnu_syscall/bsd/impl/unistd/renameatx_np.h>

#include <stddef.h>
#include <sys/errno.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/xnu_syscall/bsd/helper/stat/id_paths.h>
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/appledouble.h>
#include <darling/emulation/xnu_syscall/bsd/helper/dot_name.h>

extern char* strcpy(char* dst, const char* src);
extern __SIZE_TYPE__ strlen(const char* s);
extern int strncmp(const char* s1, const char* s2, __SIZE_TYPE__ n);
extern void* memcpy(void* dst, const void* src, __SIZE_TYPE__ n);

// bsd/sys/stdio.h and bsd/man/man2/rename.2.
#define DARWIN_RENAME_SECLUDE 0x00000001
#define DARWIN_RENAME_SWAP    0x00000002
#define DARWIN_RENAME_EXCL    0x00000004
// Newer flags of <sys/stdio.h> (macOS 26 SDK): NOFOLLOW_ANY refuses any symlink in the path, RESOLVE_BENEATH
// refuses an absolute path or one that leaves the starting directory. Observed on macOS 26.7.3: with plain
// directories both succeed, an absolute path with RESOLVE_BENEATH fails with ENOTCAPABLE, a symlink in the path
// with NOFOLLOW_ANY fails with ELOOP. Neither refusal is enforced here (they only narrow what a call may reach, so
// accepting the call is the permissive reading); SECLUDE is a namespace hint with no effect.
#define DARWIN_RENAME_NOFOLLOW_ANY    0x00000010
#define DARWIN_RENAME_RESOLVE_BENEATH 0x00000020

// linux/fs.h.
#define LINUX_RENAME_NOREPLACE 0x00000001
#define LINUX_RENAME_EXCHANGE  0x00000002

#if defined(__NR_newfstatat)
#define RENAMEX_NR_FSTATAT __NR_newfstatat
#else
#define RENAMEX_NR_FSTATAT __NR_fstatat64
#endif

// whether `to` is `from` or below it (both absolute Linux paths from vchroot_expand)
static int rename_below_itself(const char* from, const char* to)
{
	unsigned long n = strlen(from);
	return strncmp(from, to, n) == 0 && (to[n] == '/' || to[n] == '\0');
}

static int rename_exists(const char* path)
{
	unsigned long long st[32]; // room for struct stat and stat64 on every architecture
	return LINUX_SYSCALL(RENAMEX_NR_FSTATAT, LINUX_AT_FDCWD, path, st, LINUX_AT_SYMLINK_NOFOLLOW) == 0;
}

// x86Sim: RENAME_EXCL and RENAME_SWAP where the Linux file system has neither (FUSE, NFS, SMB, 9p: renameat2 says
// EINVAL). The iOS simulator only runs on APFS, which has both, and its daemons count on them: containermanagerd puts
// a new container's metadata in place with one, so on such a data root no system container was made, lsd aborted at
// every launch ("Error getting container url") and the phone stayed at the Apple logo (x86sim#630). Here they keep
// their outcome but not their atomicity: EXCL is a hard link and an unlink (a check and a rename for a directory or a
// file system without hard links), SWAP three renames through a free name, undone as far as they got when one fails.
// Linux error codes. Test: darling/tests/renamex-np.c with a directory on such a file system.
static long rename_emulated(const char* from, const char* to, unsigned int linux_flags)
{
	long ret;

	if (linux_flags == LINUX_RENAME_NOREPLACE)
	{
		ret = LINUX_SYSCALL(__NR_linkat, LINUX_AT_FDCWD, from, LINUX_AT_FDCWD, to, 0);
		if (ret == 0)
		{
			ret = LINUX_SYSCALL(__NR_unlinkat, LINUX_AT_FDCWD, from, 0);
			if (ret < 0)
				LINUX_SYSCALL(__NR_unlinkat, LINUX_AT_FDCWD, to, 0);
			return ret;
		}
		if (ret == -LINUX_EEXIST || ret == -LINUX_ENOENT)
			return ret;
		if (rename_exists(to))
			return -LINUX_EEXIST;
		return LINUX_SYSCALL(__NR_renameat, LINUX_AT_FDCWD, from, LINUX_AT_FDCWD, to);
	}

	// RENAME_SWAP: both names must exist (ENOENT otherwise, as the kernel's exchange)
	if (!rename_exists(from) || !rename_exists(to))
		return -LINUX_ENOENT;
	char tmp[sizeof(((struct vchroot_expand_args*) 0)->path) + 32];
	unsigned long n = strlen(to);
	if (n + 24 > sizeof(tmp))
		return -LINUX_ENAMETOOLONG;
	memcpy(tmp, to, n);
	memcpy(tmp + n, ".darling-swap-", 14);
	for (unsigned int i = 0; ; i++)
	{
		if (i == 100)
			return -LINUX_EEXIST;
		unsigned long v = (unsigned long) LINUX_SYSCALL(__NR_getpid) * 100 + i, p = n + 14;
		char digits[24];
		int k = 0;
		do digits[k++] = '0' + v % 10; while ((v /= 10) != 0);
		while (k > 0)
			tmp[p++] = digits[--k];
		tmp[p] = '\0';
		if (!rename_exists(tmp))
			break;
	}
	ret = LINUX_SYSCALL(__NR_renameat, LINUX_AT_FDCWD, to, LINUX_AT_FDCWD, tmp);
	if (ret < 0)
		return ret;
	ret = LINUX_SYSCALL(__NR_renameat, LINUX_AT_FDCWD, from, LINUX_AT_FDCWD, to);
	if (ret < 0)
	{
		LINUX_SYSCALL(__NR_renameat, LINUX_AT_FDCWD, tmp, LINUX_AT_FDCWD, to);
		return ret;
	}
	ret = LINUX_SYSCALL(__NR_renameat, LINUX_AT_FDCWD, tmp, LINUX_AT_FDCWD, from);
	if (ret < 0)
	{
		LINUX_SYSCALL(__NR_renameat, LINUX_AT_FDCWD, to, LINUX_AT_FDCWD, from);
		LINUX_SYSCALL(__NR_renameat, LINUX_AT_FDCWD, tmp, LINUX_AT_FDCWD, to);
	}
	return ret;
}

long sys_renameatx_np(int fromfd, const char* from, int tofd, const char* to, unsigned int flags)
{
	struct vchroot_expand_args vc, vc2;
	unsigned int linux_flags = 0;
	long ret;

	if (from == NULL || to == NULL)
		return -EFAULT;

	// Only the two atomic variants have a Linux mapping; the other known flags are accepted and need no kernel
	// support. QUIRK: a bit outside all of them (0x8, 0x40, ...) is EINVAL, not ENOTSUP: undocumented, observed
	// on macOS 26.7.3 (tier 2). Test: darling/tests/renamex-np.c (unknown flag).
	if (flags & ~(DARWIN_RENAME_SECLUDE | DARWIN_RENAME_SWAP | DARWIN_RENAME_EXCL |
	              DARWIN_RENAME_NOFOLLOW_ANY | DARWIN_RENAME_RESOLVE_BENEATH))
		return -EINVAL;
	if ((flags & DARWIN_RENAME_SWAP) && (flags & DARWIN_RENAME_EXCL))
		return -EINVAL;

	if (flags & DARWIN_RENAME_SWAP)
		linux_flags = LINUX_RENAME_EXCHANGE;
	else if (flags & DARWIN_RENAME_EXCL)
		linux_flags = LINUX_RENAME_NOREPLACE;

	vc.flags = 0;
	vc.dfd = atfd(fromfd);
	strcpy(vc.path, from);
	vc2.flags = 0;
	vc2.dfd = atfd(tofd);
	strcpy(vc2.path, to);

	ret = vchroot_expand(&vc);
	if (ret < 0)
		return errno_linux_to_bsd(ret);
	ret = vchroot_expand(&vc2);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	if (darling_last_component_dots(from))
		return darling_refuse_dot_name(vc.dfd, vc.path);
	if (darling_last_component_dots(to))
		return darling_refuse_dot_name(vc2.dfd, vc2.path);

	if (linux_flags == 0)
	{
		// Behave like renameat() on hosts without renameat2() support too.
		ret = LINUX_SYSCALL(__NR_renameat, vc.dfd, vc.path, vc2.dfd, vc2.path);
	}
	else
	{
		ret = LINUX_SYSCALL(__NR_renameat2, vc.dfd, vc.path, vc2.dfd, vc2.path, linux_flags);
		if (ret == -LINUX_EOPNOTSUPP || ret == -LINUX_ENOSYS)
			return -ENOTSUP;
		// EINVAL is also a directory moved below itself: that one stays EINVAL, as on macOS
		if (ret == -LINUX_EINVAL && !rename_below_itself(vc.path, vc2.path) &&
			!(linux_flags == LINUX_RENAME_EXCHANGE && rename_below_itself(vc2.path, vc.path)))
			ret = rename_emulated(vc.path, vc2.path, linux_flags);
	}

	if (ret < 0)
		return errno_linux_to_bsd(ret);

	// The AppleDouble file with the extended attributes of the file is renamed with it. Not for a swap of two
	// names: there the sidecars would have to be swapped too (not done).
	if (!(flags & DARWIN_RENAME_SWAP))
	{
		appledouble_rename(vc.dfd, vc.path, vc2.dfd, vc2.path);
		darling_id_paths_renamed(vc.path, vc2.path);
	}
	return 0;
}
