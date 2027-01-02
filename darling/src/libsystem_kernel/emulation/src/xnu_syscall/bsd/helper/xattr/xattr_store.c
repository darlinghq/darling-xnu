/*
 * Copyright (C) 2026 Lubos Dolezel
 *
 * Extended attributes: the host's "user." attributes first, the AppleDouble sidecar for what they cannot hold.
 *
 * - An attribute is set natively whenever the host takes it. It goes to the sidecar when the host refuses it
 *   because it is too big (E2BIG), does not fit the file system's attribute space (ENOSPC) or because the file
 *   system has no user attributes (EOPNOTSUPP), which is when macOS uses its AppleDouble files too.
 * - An attribute is in one of the two stores, never in both: setting it in one removes it from the other.
 * - Reading, listing and removing look at both.
 * - The resource fork is written the way macOS writes it: setxattr writes the data at `position` and the fork
 *   keeps its old end if the data stops short of it, so a position other than 0 and a shorter value both work
 *   on the part of the fork they cover; getxattr reads from `position` and stops at the end of the buffer.
 *   A fork in the sidecar is written and read where it is, as xnu does (appledouble_write_rsrc), so a fork
 *   that is written in pieces costs what is written; a native one is rewritten whole, which the host's limit
 *   on the size of an attribute keeps small.
 */

#include <darling/emulation/xnu_syscall/bsd/helper/xattr/xattr_store.h>
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/appledouble.h>
#include <darling/emulation/xnu_syscall/bsd/impl/xattr/xattr_utils.h>

#include <sys/fcntl.h>
#include <sys/stat.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/common/internal_fd.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/mount_statx.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/conversion/fcntl/fcntl.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/linux_premigration/ext/darling-nanosleep.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/fcntl.h>
#include <darling/emulation/xnu_syscall/bsd/impl/mman/mman.h>
#include <darling/emulation/xnu_syscall/bsd/impl/wrapped/shm_open.h>
#include <darling/emulation/xnu_syscall/mach/impl/mach_time.h>

#ifdef __NR_newfstatat
#	define XS_STATAT __NR_newfstatat
#else
#	define XS_STATAT __NR_fstatat64
#endif
#ifdef __NR_fstat64
#	define XS_FSTAT __NR_fstat64
#else
#	define XS_FSTAT __NR_fstat
#endif

#define XS_PATH_MAX 4128
#ifndef LINUX_O_PATH
#	define LINUX_O_PATH 0x200000
#endif

static int xs_is_rsrc(const char* name)
{
	const char* rsrc = APPLEDOUBLE_RESOURCEFORK_NAME;

	while (*name != '\0' && *name == *rsrc)
	{
		name++;
		rsrc++;
	}
	return *name == *rsrc;
}

// Darling's mark of a file with a sidecar (appledouble.h): the guest cannot read, set or remove it
static int xs_is_reserved(const char* name)
{
	return name != NULL && !__builtin_strcmp(name, APPLEDOUBLE_MARK_DARWIN_NAME);
}

static void* xs_alloc(unsigned long size)
{
	void* p = sys_mmap(NULL, size ? size : 1, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	if ((unsigned long) p > (unsigned long) -4096)
		return NULL;
	return p;
}

static void xs_free(void* p, unsigned long size)
{
	if (p != NULL)
		sys_munmap(p, size ? size : 1);
}

// A host error of a native attribute call as the BSD one
static long xs_native_error(long linux_ret)
{
	return errno_linux_xattr_to_bsd((int) linux_ret);
}

// The errors with which the host says it cannot keep this attribute, so that the sidecar does
static int xs_is_overflow(long linux_ret)
{
	return linux_ret == -LINUX_E2BIG || linux_ret == -LINUX_ENOSPC || linux_ret == -LINUX_EOPNOTSUPP;
}

// The errors that say that the native store does not have the attribute
static int xs_is_missing(long linux_ret)
{
	return linux_ret == -LINUX_ENODATA || linux_ret == -LINUX_EOPNOTSUPP;
}

/*
 * The host path for the sidecar. Return 0 on success, 1 for no path, or a negative BSD error.
 */
// The buffer xs_location() needs: only a descriptor's name has to be asked for. The stack can be small.
#define XS_LOCATION_SIZE(t) ((t)->fd < 0 ? 1 : XS_PATH_MAX)

static int xs_location(const struct xattr_target* t, int* dfd, const char** path, char* buf)
{
	char link[48];
	long r;

	if (t->fd < 0)
	{
		*dfd = t->dfd;
		*path = t->path;
		return 0;
	}

	__simple_sprintf(link, "/proc/self/fd/%d", t->fd);
#if defined(__NR_readlink)
	r = LINUX_SYSCALL(__NR_readlink, link, buf, XS_PATH_MAX - 1);
#else
	r = LINUX_SYSCALL(__NR_readlinkat, LINUX_AT_FDCWD, link, buf, XS_PATH_MAX - 1);
#endif
	if (r < 0)
		return errno_linux_to_bsd(r);
	if (r == XS_PATH_MAX - 1)
		return -ENAMETOOLONG;
	if (r == 0 || buf[0] != '/')
		return 1;
	buf[r] = '\0';
	// Linux appends this suffix to unlinked names, but it can also be
	// part of a live filename. Never use a different file's sidecar.
	if (r >= 10 && !__builtin_memcmp(buf + r - 10, " (deleted)", 10))
	{
		struct linux_stat file, named;

		r = LINUX_SYSCALL(XS_FSTAT, t->fd, &file);
		if (r < 0)
			return errno_linux_to_bsd(r);
		if (file.st_nlink == 0)
			return 1;
		r = LINUX_SYSCALL(XS_STATAT, LINUX_AT_FDCWD, buf, &named, LINUX_AT_SYMLINK_NOFOLLOW);
		// the opened name is gone while another link keeps the file
		if (r == -LINUX_ENOENT)
			return 1;
		if (r < 0)
			return errno_linux_to_bsd(r);
		if (file.st_ino != named.st_ino || file.st_dev != named.st_dev)
			return -EAGAIN;
	}
	*dfd = LINUX_AT_FDCWD;
	*path = buf;
	return 0;
}

static long xs_nat_get(const struct xattr_target* t, const char* lname, void* value, unsigned long size);

/*
 * Whether the mounted file system says that its own attributes are all there are (a FUSE file system of ours, by the
 * attribute "darling.volume.xattrs" of each file). There is no sidecar to look for then. A volume can have hundreds of
 * thousands of files without the attribute that is asked for, so the answer is kept: the host never gives the number of
 * a mount to another one. It is asked for each time on hosts without these numbers (before Linux 6.8) and in 32-bit
 * processes, which could read half of a kept answer.
 */
static int xs_native_is_complete(const struct xattr_target* t)
{
	char value;
#if defined(__NR_statx) && defined(__LP64__)
	static uint64_t known[4]; // the number of the mount and the answer in the lowest bit; 0 is free
	uint64_t* place;
	struct attribute_mount_statx info;
	const unsigned unique = 0x4000; // STATX_MNT_ID_UNIQUE
	unsigned flags = 0x4000 /* AT_STATX_DONT_SYNC */ | (t->fd >= 0 ? 0x1000 /* AT_EMPTY_PATH */ : 0) |
		(t->fd < 0 && t->nofollow ? LINUX_AT_SYMLINK_NOFOLLOW : 0);
	uint64_t entry;
	long r;

	r = LINUX_SYSCALL(__NR_statx, t->fd >= 0 ? t->fd : LINUX_AT_FDCWD, t->fd >= 0 ? "" : t->path, flags, unique, &info);
	if (r >= 0 && (info.mask & unique) != 0)
	{
		place = &known[info.mount_id % (sizeof(known) / sizeof(known[0]))];
		entry = __atomic_load_n(place, __ATOMIC_RELAXED);
		if (entry == 0 || entry >> 1 != info.mount_id)
		{
			entry = info.mount_id << 1 | (xs_nat_get(t, "darling.volume.xattrs", &value, sizeof(value)) == 1);
			__atomic_store_n(place, entry, __ATOMIC_RELAXED);
		}
		return (int) (entry & 1);
	}
#endif
	return xs_nat_get(t, "darling.volume.xattrs", &value, sizeof(value)) == 1;
}

/*
 * The native store. These return what the host returned, a negative Linux errno.
 */
static long xs_nat_get(const struct xattr_target* t, const char* lname, void* value, unsigned long size)
{
	if (t->fd >= 0 && t->path == NULL)
		return LINUX_SYSCALL(__NR_fgetxattr, t->fd, lname, value, size);
	return LINUX_SYSCALL(t->nofollow ? __NR_lgetxattr : __NR_getxattr, t->path, lname, value, size);
}

static long xs_nat_set(const struct xattr_target* t, const char* lname, const void* value, unsigned long size,
		int flags)
{
	if (t->fd >= 0 && t->path == NULL)
		return LINUX_SYSCALL(__NR_fsetxattr, t->fd, lname, value, size, flags);
	return LINUX_SYSCALL(t->nofollow ? __NR_lsetxattr : __NR_setxattr, t->path, lname, value, size, flags);
}

static long xs_nat_remove(const struct xattr_target* t, const char* lname)
{
	if (t->fd >= 0 && t->path == NULL)
		return LINUX_SYSCALL(__NR_fremovexattr, t->fd, lname);
	return LINUX_SYSCALL(t->nofollow ? __NR_lremovexattr : __NR_removexattr, t->path, lname);
}

static int xs_sidecar_has(int have_loc, int dfd, const char* path, const char* name)
{
	return have_loc && appledouble_get(dfd, path, name, NULL, 0, 0) >= 0;
}

// the resource fork from `pos` on, out of a native attribute that is read whole
static long xs_get_rsrc_slice(const struct xattr_target* t, const char* lname, const char* name, void* value,
		unsigned long size, unsigned int pos)
{
	long len = xs_nat_get(t, lname, NULL, 0), r;

	if (len >= 0)
	{
		unsigned char* tmp = (unsigned char*) xs_alloc((unsigned long) len);
		unsigned long n = 0;

		if (tmp == NULL)
			return -ENOMEM;
		r = xs_nat_get(t, lname, tmp, (unsigned long) len);
		if (r >= 0)
		{
			if (pos < (unsigned long) r)
				n = (unsigned long) r - pos;
			if (n > size)
				n = size;
			__builtin_memcpy(value, tmp + pos, n);
			r = (long) n;
		}
		else
			r = xs_native_error(r);
		xs_free(tmp, (unsigned long) len);
		return r;
	}
	if (xs_is_missing(len))
	{
		char buf[XS_LOCATION_SIZE(t)];
		const char* path;
		int dfd;

		r = xs_location(t, &dfd, &path, buf);
		if (r != 0)
			return r < 0 ? r : -ENOATTR;
		return appledouble_get(dfd, path, name, value, size, pos);
	}
	return xs_native_error(len);
}

// The sidecar of a descriptor is found by the name the file has at that moment. Whether to ask again after `result`:
// the file may have been renamed meanwhile. ENOENT says so, whether the file is marked already or not; ENOATTR may
// for a marked file, the only kind with a sidecar to miss.
static int xs_moved(const struct xattr_target* t, long result, int* tries)
{
	if (t->fd < 0 || (result != -ENOENT && result != -ENOATTR) || (*tries)++ >= (result == -ENOENT ? 100 : 4))
		return 0;
	return result == -ENOENT || LINUX_SYSCALL(__NR_fgetxattr, t->fd, APPLEDOUBLE_MARK, NULL, 0) >= 0;
}

static long xs_store_get(const struct xattr_target* t, const char* name, void* value, unsigned long size,
		unsigned int pos, int options)
{
	char lname[XATTR_LINUX_NAME_BUFSIZE];
	char buf[XS_LOCATION_SIZE(t)];
	const char* path;
	int dfd, rsrc = xs_is_rsrc(name);
	long r;

	// QUIRK: a position other than 0 is EINVAL for every attribute but the resource fork. The man page says only
	// that it is reserved for them. Evidence: black-box observation on macOS 26.7.3 and 10.14.4, APFS and FAT
	// (tier 2): getxattr and setxattr of a small attribute with position 5 fail with EINVAL.
	// Test: tests/src/xattr_appledouble.c (a position on an attribute that is not the resource fork)
	if (pos != 0 && !rsrc)
		return -EINVAL;
	if (xs_is_reserved(name))
		return -ENOATTR;

	r = xattr_name_to_linux(name, lname);
	if (r < 0)
		return r;

	// a NULL value asks for the size of the attribute, whatever size says
	if (value == NULL)
	{
		size = 0;
		pos = 0;
	}

	if (rsrc && pos != 0)
		return xs_get_rsrc_slice(t, lname, name, value, size, pos);

	r = xs_nat_get(t, lname, value, size);
	if (r >= 0)
		return r;

	// QUIRK: reading the resource fork into a buffer that is too small is not an error (ERANGE, as for any other
	// attribute), it returns the bytes that fit. Not documented. Evidence: black-box observation on macOS 26.7.3
	// and 10.14.4, volumes of FAT (tier 2): getxattr of a 3 MB fork into a 16-byte buffer returns 16.
	// Test: tests/src/xattr_appledouble.c (resource fork read into a small buffer)
	if (rsrc && r == -LINUX_ERANGE)
		return xs_get_rsrc_slice(t, lname, name, value, size, 0);

	if (!xs_is_missing(r))
		return xs_native_error(r);
	if (xs_native_is_complete(t))
		return -ENOATTR;
	r = xs_location(t, &dfd, &path, buf);
	if (r != 0)
		return rsrc && r < 0 ? r : -ENOATTR;
	return appledouble_get(dfd, path, name, value, size, 0);
}

long xattr_store_get(const struct xattr_target* t, const char* name, void* value, unsigned long size,
		unsigned int pos, int options)
{
	int tries = 0;
	long r;

	do
		r = xs_store_get(t, name, value, size, pos, options);
	while (xs_moved(t, r, &tries));
	return r;
}

// Sets an attribute in whichever store takes it (not the position rules of the resource fork).
static long xs_set_plain(const struct xattr_target* t, const char* name, const void* value, unsigned long size,
		int options)
{
	char lname[XATTR_LINUX_NAME_BUFSIZE];
	char buf[XS_LOCATION_SIZE(t)];
	const char* path = NULL;
	int dfd = 0, have_loc, sopts = options;
	int flags = xattr_options_to_linux_flags(options);
	long r, rr;

	r = xattr_name_to_linux(name, lname);
	if (r < 0)
		return r;
	r = xs_location(t, &dfd, &path, buf);
	if (r < 0 && xs_is_rsrc(name))
		return r;
	have_loc = r == 0;

	// the attribute may already exist in the sidecar
	if ((options & DARWIN_XATTR_CREATE) && xs_sidecar_has(have_loc, dfd, path, name))
		return -EEXIST;

	r = xs_nat_set(t, lname, value, size, flags);
	if (r == -LINUX_ENODATA && (options & DARWIN_XATTR_REPLACE) && xs_sidecar_has(have_loc, dfd, path, name))
	{
		// it is in the sidecar: it moves to the native store if the host takes it
		r = xs_nat_set(t, lname, value, size, flags & ~LINUX_XATTR_REPLACE);
	}
	if (r >= 0)
	{
		// the value is native now, not also in the sidecar
		if (have_loc)
			appledouble_remove(dfd, path, name);
		return 0;
	}
	if (!xs_is_overflow(r) || !have_loc)
		return xs_native_error(r);

	// the host cannot keep it
	if (r != -LINUX_EOPNOTSUPP)
	{
		// the native store may have it, which is a replacement; CREATE and REPLACE are judged on both stores
		if (xs_nat_get(t, lname, NULL, 0) >= 0)
		{
			if (options & DARWIN_XATTR_CREATE)
				return -EEXIST;
			sopts &= ~DARWIN_XATTR_REPLACE;
		}
	}
	rr = appledouble_set(dfd, path, name, value, size, sopts);
	if (rr == APPLEDOUBLE_UNUSABLE)
		return xs_native_error(r);
	if (rr < 0)
		return rr;

	// no stale native copy of what the sidecar has now
	if (r != -LINUX_EOPNOTSUPP)
		xs_nat_remove(t, lname);
	return 0;
}

// A partial native write replaces the whole attribute. Serialize the size
// check, read and replacement, including moves to the sidecar and removals.
// Use independent open descriptions even for writers sharing the same fd.
// Locking the data file itself would interfere with the caller's locks.
struct xs_update
{
	struct xattr_target file;
	char link[32];
	int lock;
};

// shm_open applies the process umask. Restore owner access only on a
// newly created object. A concurrent creator may still be setting its mode.
static long xs_lock_object(const char* name)
{
	const int flags = O_RDWR | O_CLOEXEC;
	long fd, r;

	for (int tries = 0; ; tries++)
	{
		fd = sys_shm_open(name, flags, 0);
		if (fd == -ENOENT)
		{
			fd = sys_shm_open(name, flags | O_CREAT | O_EXCL, 0600);
			if (fd >= 0)
			{
				r = LINUX_SYSCALL(__NR_fchmod, fd, 0600);
				if (r >= 0)
					return fd;
				LINUX_SYSCALL(__NR_close, fd);
				return errno_linux_to_bsd(r);
			}
		}
		if (tries == 10 || (fd != -EEXIST && fd != -EACCES))
			return fd;
		r = __darling_nanosleep(0, 0, 1000000);
		if (r != 0)
			return -r;
	}
}

// One byte per inode in an empty object shared by this host user's processes.
// File offsets are signed, so the high bit of the inode goes in the name.
// Keep the object: unlinking it would let new openers lock a different inode.
static int xs_open_lock(const struct linux_stat* st, struct bsd_flock* range)
{
	struct linux_stat check;
	char name[32];
	unsigned int uid;
	long fd, r;

#ifdef __NR_geteuid32
	uid = LINUX_SYSCALL(__NR_geteuid32);
#else
	uid = LINUX_SYSCALL(__NR_geteuid);
#endif
	__simple_snprintf(name, sizeof(name), "/du%u-%x-%llx", (unsigned int) (st->st_ino >> 63),
			uid, (unsigned long long) st->st_dev);
	fd = xs_lock_object(name);
	if (fd < 0)
		return fd;
	r = LINUX_SYSCALL(XS_FSTAT, fd, &check);
	if (r < 0 || !S_ISREG(check.st_mode) || check.st_uid != uid)
	{
		LINUX_SYSCALL(__NR_close, fd);
		return r < 0 ? errno_linux_to_bsd(r) : -EPERM;
	}
	range->l_start = st->st_ino & 0x7fffffffffffffffULL;
	range->l_len = 1;
	return fd;
}

static long xs_begin_update(const struct xattr_target* t, struct xs_update* u, int setting)
{
	struct bsd_flocktimeout wait = {0};
	struct linux_stat st;
	long r;

	// Pin both kinds of input before choosing the lock. A rename may
	// replace a path and dup2 may reuse a descriptor while we wait.
	// Closing a normal duplicate would drop POSIX locks on the data file.
	int flags = LINUX_O_PATH | LINUX_O_CLOEXEC;
	long mode = 0;

	if (t->fd >= 0)
	{
		mode = LINUX_SYSCALL(__NR_fcntl, t->fd, LINUX_F_GETFL, 0);
		if (mode < 0)
			return errno_linux_to_bsd(mode);
		if (mode & LINUX_O_PATH)
			return -EBADF;
		__simple_sprintf(u->link, "/proc/self/fd/%d", t->fd);
		r = LINUX_SYSCALL(__NR_openat, LINUX_AT_FDCWD, u->link, flags, 0);
		if (r == -LINUX_ENOENT)
			return -EBADF;
	}
	else
	{
		if (t->path == NULL)
			return -EBADF;
		if (t->nofollow)
			flags |= LINUX_O_NOFOLLOW;
		r = LINUX_SYSCALL(__NR_openat, t->dfd, t->path, flags, 0);
	}
	if (r < 0)
		return errno_linux_to_bsd(r);

	// Linux f*xattr rejects O_PATH. Use the proc link for native calls
	// and the pinned descriptor for the current sidecar location.
	u->file = *t;
	u->file.fd = darling_internal_fd(r);
	__simple_sprintf(u->link, "/proc/self/fd/%d", u->file.fd);
	u->file.path = u->link;
	u->file.nofollow = 0;

	r = LINUX_SYSCALL(XS_FSTAT, u->file.fd, &st);
	if (r < 0)
	{
		r = errno_linux_to_bsd(r);
		goto fail;
	}
	// QUIRK: a directory has no resource fork: setting it is EPERM. Not documented. Evidence: black-box
	// observation on macOS 10.14.4, a FAT volume (tier 2); macOS 26.7.3 reports EINVAL there, the older
	// result is followed.
	// Test: tests/src/xattr_appledouble.c (the resource fork of a directory)
	if (setting && S_ISDIR(st.st_mode))
	{
		r = -EPERM;
		goto fail;
	}

	r = xs_open_lock(&st, &wait.fl);
	if (r < 0)
		goto fail;
	u->lock = darling_internal_fd(r);
	wait.fl.l_type = F_WRLCK;
	// Bound the wait if a process exits mid-update with a descriptor in a child.
	// setxattr() and removexattr() have no EINTR: a signal handler does not end the wait.
	wait.tv_nsec = 100000000;
	uint64_t deadline = darling_monotonic_ns() + 5000000000ull;
	do
		r = sys_fcntl_nocancel(u->lock, F_OFD_SETLKWTIMEOUT, (long) &wait);
	while ((r == -EINTR || r == -ETIMEDOUT) && darling_monotonic_ns() < deadline);
	if (r == 0)
		return 0;
	LINUX_SYSCALL(__NR_close, u->lock);
	if (r == -ETIMEDOUT || r == -EINTR)
		r = -EAGAIN;
fail:
	LINUX_SYSCALL(__NR_close, u->file.fd);
	return r;
}

static void xs_end_update(const struct xs_update* u)
{
	// The description is private to this update, but a concurrent fork
	// may have inherited it. Release its lock before closing our copy.
	struct bsd_flock unlock = {0};
	unlock.l_type = F_UNLCK;
	sys_fcntl_nocancel(u->lock, F_OFD_SETLK, (long) &unlock);
	LINUX_SYSCALL(__NR_close, u->lock);
	LINUX_SYSCALL(__NR_close, u->file.fd);
}

static long xs_set_rsrc(const struct xattr_target* t, const char* name, const void* value, unsigned long size,
		unsigned int pos, int options)
{
	unsigned long long end = (unsigned long long) pos + size;
	unsigned long existing = 0, newlen;
	unsigned char* tmp;
	long len, r;

	if (end > 0xffffffffull)
		return -EINVAL;

	len = xattr_store_get(t, name, NULL, 0, 0, 0);
	if (len < 0 && len != -ENOATTR)
		return len;
	if ((options & DARWIN_XATTR_CREATE) && len >= 0)
		return -EEXIST;
	if ((options & DARWIN_XATTR_REPLACE) && len < 0)
		return -ENOATTR;
	if (len > 0)
		existing = (unsigned long) len;

	// QUIRK: an empty write at a position other than 0 succeeds and changes nothing, also beyond the end of the
	// fork: it does not grow it. Not documented. Evidence: black-box observation on macOS 26.7.3 and 10.14.4, APFS
	// volumes (tier 2). (On a FAT volume, 10.14.4 leaves a file whose attributes cannot be read any more, and 26.7.3
	// refuses to write the fork at all; neither is followed.) Test: test_resource_fork_empty_write in
	// darling's xattr_appledouble
	if (size == 0 && pos != 0)
		return 0;

	if (pos == 0 && size >= existing)
		return xs_set_plain(t, name, value, size, 0);

	// a fork in the sidecar stays there (it only grows) and is written where it is
	if (existing != 0)
	{
		char lname[XATTR_LINUX_NAME_BUFSIZE];
		char buf[XS_LOCATION_SIZE(t)];
		const char* path;
		int dfd;

		r = xattr_name_to_linux(name, lname);
		if (r < 0)
			return r;
		if (xs_is_missing(xs_nat_get(t, lname, NULL, 0)))
		{
			r = xs_location(t, &dfd, &path, buf);
			if (r != 0)
				return r < 0 ? r : -EAGAIN;
			r = appledouble_write_rsrc(dfd, path, value, size, pos);
			if (r != APPLEDOUBLE_REWRITE)
				return r;
		}
	}

	// QUIRK: setxattr of the resource fork writes the data at `position` and leaves the rest of the fork alone:
	// the fork grows if the data ends beyond its end and never shrinks, and the bytes between an old end and a
	// position beyond it are zeroes. Not documented. Evidence: black-box observation on macOS 26.7.3 and 10.14.4,
	// volumes of APFS and FAT (tier 2): setting 500 bytes over a 1000-byte fork leaves a 1000-byte fork, setting
	// 4 bytes at position 10 of a 2000-byte fork changes those 4 bytes only. The sidecar format of xnu behaves
	// this way by construction too.
	// Test: tests/src/xattr_appledouble.c (resource fork written at a position, and with a shorter value)
	newlen = existing > end ? existing : (unsigned long) end;
	tmp = (unsigned char*) xs_alloc(newlen);
	if (tmp == NULL)
		return -ENOMEM;
	if (existing != 0)
	{
		r = xattr_store_get(t, name, tmp, existing, 0, 0);
		if (r < 0)
		{
			xs_free(tmp, newlen);
			return r;
		}
	}
	if (size != 0)
		__builtin_memcpy(tmp + pos, value, size);
	r = xs_set_plain(t, name, tmp, newlen, 0);
	xs_free(tmp, newlen);
	return r;
}

static long xs_store_set(const struct xattr_target* t, const char* name, const void* value, unsigned long size,
		unsigned int pos, int options)
{
	if (xs_is_reserved(name))
		return -EPERM;
	if (xs_is_rsrc(name))
	{
		struct xs_update u;
		long r = xs_begin_update(t, &u, 1);

		if (r < 0)
			return r;
		r = xs_set_rsrc(&u.file, name, value, size, pos, options);
		xs_end_update(&u);
		return r;
	}
	// a position is for the resource fork only (see xattr_store_get)
	if (pos != 0)
		return -EINVAL;
	return xs_set_plain(t, name, value, size, options);
}

long xattr_store_set(const struct xattr_target* t, const char* name, const void* value, unsigned long size,
		unsigned int pos, int options)
{
	int tries = 0;
	long r;

	do
		r = xs_store_set(t, name, value, size, pos, options);
	while (xs_moved(t, r, &tries));
	return r;
}

static long xs_remove(const struct xattr_target* t, const char* name)
{
	char lname[XATTR_LINUX_NAME_BUFSIZE];
	char buf[XS_LOCATION_SIZE(t)];
	const char* path;
	int dfd;
	long nr, sr = -ENOATTR;

	nr = xattr_name_to_linux(name, lname);
	if (nr < 0)
		return nr;

	int location = xs_location(t, &dfd, &path, buf);
	if (location < 0 && xs_is_rsrc(name))
		return location;
	nr = xs_nat_remove(t, lname);
	if (location == 0)
		sr = appledouble_remove(dfd, path, name);

	if (nr >= 0 || sr >= 0)
		return 0;
	if (sr != -ENOATTR && sr != APPLEDOUBLE_UNUSABLE)
		return sr;
	if (xs_is_missing(nr))
		return -ENOATTR;
	return xs_native_error(nr);
}

static long xs_store_remove(const struct xattr_target* t, const char* name, int options)
{
	struct xs_update u;
	long r;

	if (xs_is_reserved(name))
		return -ENOATTR;
	if (!xs_is_rsrc(name))
		return xs_remove(t, name);
	r = xs_begin_update(t, &u, 0);
	if (r < 0)
		return r;
	r = xs_remove(&u.file, name);
	xs_end_update(&u);
	return r;
}

long xattr_store_remove(const struct xattr_target* t, const char* name, int options)
{
	int tries = 0;
	long r;

	do
		r = xs_store_remove(t, name, options);
	while (xs_moved(t, r, &tries));
	return r;
}

long xattr_store_list(const struct xattr_target* t, char* namebuf, unsigned long size, int options)
{
	char buf[XS_LOCATION_SIZE(t)];
	const char* path;
	int dfd, tries;
	char* extra = NULL;
	unsigned long extra_size = 0, extra_len = 0;
	long r;

	// the names in the sidecar
	if (!xs_native_is_complete(t) && xs_location(t, &dfd, &path, buf) == 0)
	{
		for (tries = 0; tries < 3; tries++)
		{
			r = appledouble_list(dfd, path, NULL, 0);
			if (r <= 0)
				break;
			extra = (char*) xs_alloc((unsigned long) r);
			if (extra == NULL)
				return -ENOMEM;
			extra_size = (unsigned long) r;
			if (appledouble_list(dfd, path, extra, extra_size) == r)
			{
				extra_len = extra_size;
				break;
			}
			// the sidecar changed in between
			xs_free(extra, extra_size);
			extra = NULL;
		}
	}

	if (t->fd < 0)
		r = xattr_list_to_darwin(t->nofollow ? __NR_llistxattr : __NR_listxattr, (long) t->path, namebuf, size,
				extra, extra_len);
	else
	{
		struct linux_stat st;
		char link[48];
		long n = LINUX_SYSCALL(XS_FSTAT, t->fd, &st);

		if (n < 0)
			r = errno_linux_to_bsd(n);
		else if (S_ISLNK(st.st_mode))
		{
			// for a symbolic link the host list call takes the path
			char lpath[XS_PATH_MAX];

			__simple_sprintf(link, "/proc/self/fd/%d", t->fd);
#if defined(__NR_readlink)
			n = LINUX_SYSCALL(__NR_readlink, link, lpath, sizeof(lpath) - 1);
#else
			n = LINUX_SYSCALL(__NR_readlinkat, LINUX_AT_FDCWD, link, lpath, sizeof(lpath) - 1);
#endif
			if (n < 0)
				r = errno_linux_to_bsd(n);
			else
			{
				lpath[n] = '\0';
				r = xattr_list_to_darwin(__NR_llistxattr, (long) lpath, namebuf, size, extra, extra_len);
			}
		}
		else
			r = xattr_list_to_darwin(__NR_flistxattr, t->fd, namebuf, size, extra, extra_len);
	}

	xs_free(extra, extra_size);
	return r;
}

unsigned long long xattr_store_rsrc_length(const struct xattr_target* t)
{
	long r = xattr_store_get(t, APPLEDOUBLE_RESOURCEFORK_NAME, NULL, 0, 0, 0);
	return r < 0 ? 0 : (unsigned long long) r;
}
