#ifndef DARLING_BSDFLAGS_H
#define DARLING_BSDFLAGS_H
// BSD file flags (chflags(2): UF_NODUMP, UF_HIDDEN, UF_TRACKED, ...) kept in the Linux extended attribute
// "user.darling.bsdflags" (a native-endian u32; absent = 0), and reported as st_flags by stat and ATTR_CMN_FLAGS by
// getattrlist. Linux has no such flags (its FS_IOC_SETFLAGS ones are different and mostly need root), so chflags
// used to fail with ENOTSUP. Nothing acts on a flag (UF_IMMUTABLE does not stop writes): they are bookkeeping, as on
// a file system that stores but does not enforce them. Only regular files and directories can carry a user xattr on
// Linux; a symlink, or a file system without user xattrs, reports 0 and refuses a change.
// The attribute is hidden from listxattr (xattr_utils.h).
#include <stdint.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>

#define DARLING_BSDFLAGS_XATTR "user.darling.bsdflags"

// Linux path of fd (works for O_PATH descriptors too), in buf (>= 32 bytes)
static inline const char* darling_bsdflags_fd_path(int fd, char* buf)
{
	__simple_sprintf(buf, "/proc/self/fd/%d", fd);
	return buf;
}

static inline uint32_t darling_bsdflags_get(const char* lpath, int nofollow)
{
	uint32_t v = 0;
	long r = LINUX_SYSCALL(nofollow ? __NR_lgetxattr : __NR_getxattr, lpath, DARLING_BSDFLAGS_XATTR, &v, sizeof(v));
	return r == sizeof(v) ? v : 0;
}

// path relative to dfd (Linux AT_FDCWD = -100 or a descriptor), as fstatat takes it
static inline uint32_t darling_bsdflags_get_at(int dfd, const char* path, int nofollow)
{
	if (path[0] == '/' || dfd == -100)
		return darling_bsdflags_get(path, nofollow);
	char buf[1100];
	__simple_snprintf(buf, sizeof(buf), "/proc/self/fd/%d/%s", dfd, path);
	return darling_bsdflags_get(buf, nofollow);
}

// fgetxattr does no path walk, which keeps fstat cheap; an O_PATH descriptor refuses it (EBADF) and is read through
// its /proc/self/fd path instead
static inline uint32_t darling_bsdflags_get_fd(int fd)
{
	uint32_t v = 0;
	long r = LINUX_SYSCALL(__NR_fgetxattr, fd, DARLING_BSDFLAGS_XATTR, &v, sizeof(v));
	if (r == sizeof(v))
		return v;
	if (r == -9 /* EBADF */)
	{
		char buf[32];
		return darling_bsdflags_get(darling_bsdflags_fd_path(fd, buf), 0);
	}
	return 0;
}

// only regular files and directories can carry a user xattr on Linux; asking for any other type is a wasted syscall
static inline int darling_bsdflags_applies(unsigned int linux_mode)
{
	unsigned int fmt = linux_mode & 0170000;
	return fmt == 0100000 || fmt == 0040000;
}

static inline long darling_bsdflags_write(const char* lpath, uint32_t v)
{
	if (v == 0)
	{
		long r = LINUX_SYSCALL(__NR_removexattr, lpath, DARLING_BSDFLAGS_XATTR);
		// nothing to clear when there is no attribute (ENODATA) or the file system has no user xattrs (ENOTSUP)
		return (r == 0 || r == -61 /* ENODATA */ || r == -95 /* EOPNOTSUPP */) ? 0 : r;
	}
	return LINUX_SYSCALL(__NR_setxattr, lpath, DARLING_BSDFLAGS_XATTR, &v, sizeof(v), 0);
}

// returns 0 or a negative Linux errno
static inline long darling_bsdflags_set(const char* lpath, uint32_t v)
{
	long r = darling_bsdflags_write(lpath, v);
	if (r != -13 /* EACCES */)
		return r;
	// Linux wants write permission for a user xattr, chflags(2) only ownership, so add it for the call. Go through one
	// descriptor, so that a rename cannot redirect a chmod; chmod by a non-member of its group drops a setgid bit
	int fd = LINUX_SYSCALL(__NR_openat, -100 /* AT_FDCWD */, lpath, 010000000 /* O_PATH */ | LINUX_O_CLOEXEC, 0);
	if (fd < 0)
		return r;
	char buf[32];
	const char* path = darling_bsdflags_fd_path(fd, buf);
	struct linux_stat st;
	uint32_t old;
#ifdef __NR_geteuid32
	const int nr_geteuid = __NR_geteuid32; // the plain i386 one has 16-bit ids
#else
	const int nr_geteuid = __NR_geteuid;
#endif
#ifdef __NR_newfstatat
	if (LINUX_SYSCALL(__NR_newfstatat, -100, path, &st, 0) >= 0)
#else
	if (LINUX_SYSCALL(__NR_fstatat64, -100, path, &st, 0) >= 0)
#endif
	{
		if (v == 0 && (uint32_t) st.st_uid == (uint32_t) LINUX_SYSCALL(nr_geteuid)
				&& LINUX_SYSCALL(__NR_getxattr, path, DARLING_BSDFLAGS_XATTR, &old, sizeof(old)) == -61 /* ENODATA */)
			r = 0;
		else if (darling_bsdflags_applies(st.st_mode) && !(st.st_mode & 02200 /* S_ISGID | S_IWUSR */)
				&& LINUX_SYSCALL(__NR_fchmodat, -100, path, (st.st_mode & 07777) | 0200) >= 0)
		{
			r = darling_bsdflags_write(path, v);
			LINUX_SYSCALL(__NR_fchmodat, -100, path, st.st_mode & 07777);
		}
	}
	close_internal(fd);
	return r;
}

#endif
