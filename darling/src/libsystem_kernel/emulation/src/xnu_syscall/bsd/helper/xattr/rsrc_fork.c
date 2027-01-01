/*
 * Copyright (C) 2026 Lubos Dolezel
 *
 * "<file>/..namedfork/rsrc": the resource fork of a file as a path.
 *
 * Opening it gives a descriptor of a private unlinked file (memfd) filled from the attribute store
 * (xattr_store.h), so reading, seeking, mapping, dup and fork are the host's. A descriptor opened for writing
 * is written back to the store, through a descriptor of the file that is kept beside it, when it is closed or
 * replaced, on fsync, before exec and at exit.
 *
 * Known limits: two openers do not see each other's writes before one is written back; a process that is killed
 * loses what it has not written back; a descriptor that reaches another program (exec, SCM_RIGHTS) is a plain
 * file there.
 *
 * A descriptor is written back if what it holds differs from what it held when it was opened (writes through a
 * mapping do not move the modification time of the private file).
 *
 * QUIRK: the behaviour of the path is not in current documentation (it was once described in Apple's technical
 * notes). Evidence: black-box observation on macOS 26.7.3 and 10.14.4, APFS (tier 2): the exact suffix (with
 * "file//" or "file/./" before it); a file without a fork is ENOENT without O_CREAT, and O_EXCL refuses only a
 * fork that exists; a symbolic link that is not followed has no fork; stat reports the file with the length of
 * the fork; access() succeeds only to ask whether a fork exists; truncate, chmod, utimes, rename, link and
 * getattrlist are EPERM; unlink is ENOENT without a fork and ENOTSUP with one. Not reproduced: after an empty
 * open with O_CREAT, macOS still answers EEXIST to O_CREAT and O_EXCL although no attribute exists.
 * Test: tests/src/namedfork_rsrc.c
 */

#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getuid.h>
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/rsrc_fork.h>
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/xattr_store.h>
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/appledouble.h>

#include <sys/errno.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <stdbool.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/common/internal_fd.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/fdpath.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/nofile_limit.h>
#include <darling/emulation/xnu_syscall/bsd/impl/mman/mman.h>

#ifdef __NR_newfstatat
#	define RF_STATAT __NR_newfstatat
#else
#	define RF_STATAT __NR_fstatat64
#endif
#ifdef __NR_fstat64
#	define RF_FSTAT __NR_fstat64
#else
#	define RF_FSTAT __NR_fstat
#endif
#ifdef __NR_ftruncate64
#	define RF_FTRUNCATE __NR_ftruncate64
#else
#	define RF_FTRUNCATE __NR_ftruncate
#endif

#define RF_MFD_CLOEXEC 1
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/conversion/time/utimes.h>

#define RF_UTIME_NOW ((1l << 30) - 1l)
#define RF_UTIME_OMIT ((1l << 30) - 2l)
#define RF_MAX 128

static const char rf_suffix[] = "/..namedfork/rsrc";

enum { rf_free = 0, rf_writing = 1, rf_used = 2 };

struct rf_slot
{
	int state;
	int fd;
	int base;   // a descriptor of the file, in the internal range
	int writable;
	unsigned long long ino;   // of the private file, to tell a number that was reused behind our back
	unsigned long long size;  // what the file held when it was opened or written back last
	unsigned long long sum;
};

static struct rf_slot rf_slots[RF_MAX];
int rsrc_fork_count;


// The guest path of the file that a fork path names, resolved, in `vc`. 0, RSRC_NOT_FORK or an error.
static long rf_resolve(int dfd, const char* path, struct vchroot_expand_args* vc, struct linux_stat* st, int nofollow)
{
	unsigned long len = 0, n = sizeof(rf_suffix) - 1;
	long r;

	if (path == NULL)
		return RSRC_NOT_FORK;
	while (len < sizeof(vc->path) && path[len] != '\0')
		len++;
	if (len <= n || len >= sizeof(vc->path) || __builtin_memcmp(path + len - n, rf_suffix, n) != 0)
		return RSRC_NOT_FORK;
	len -= n;
	__builtin_memcpy(vc->path, path, len);
	// "file/./..namedfork/rsrc" and "file//..namedfork/rsrc" name the fork too
	while (len > 1 && (vc->path[len - 1] == '/' || (vc->path[len - 1] == '.' && vc->path[len - 2] == '/')))
		len--;
	vc->path[len] = '\0';

	vc->flags = nofollow ? 0 : VCHROOT_FOLLOW;
	vc->dfd = dfd;
	r = vchroot_expand(vc);
	if (r < 0)
		return errno_vchroot_to_bsd(r);
	r = LINUX_SYSCALL(RF_STATAT, vc->dfd, vc->path, st, nofollow ? LINUX_AT_SYMLINK_NOFOLLOW : 0);
	if (r < 0)
		return errno_linux_to_bsd(r);
	// a symbolic link that is not to be followed has no fork, whatever it points to
	if (S_ISLNK(st->st_mode))
		return -ENOENT;
	return S_ISREG(st->st_mode) ? 0 : RSRC_NOT_FORK;
}

// The length of the fork, -1 if the file has none
static long long rf_length(const struct xattr_target* t)
{
	long r = xattr_store_get(t, APPLEDOUBLE_RESOURCEFORK_NAME, NULL, 0, 0, 0);
	return r < 0 ? -1 : (long long) r;
}

static void rf_set_size(struct linux_stat* st, unsigned long long size)
{
	st->st_size = size;
	st->st_blocks = (size + 4095) / 4096 * 8;
}

long rsrc_fork_stat(int dfd, const char* path, struct linux_stat* st, int nofollow)
{
	struct vchroot_expand_args vc;
	long r = rf_resolve(dfd, path, &vc, st, nofollow);

	if (r != 0)
		return r;

	struct xattr_target t = { -1, vc.dfd, vc.path, 0 };
	long long length = rf_length(&t);

	if (length < 0)
		return -ENOENT;
	rf_set_size(st, (unsigned long long) length);
	return 0;
}

static long rf_has_fork(int dfd, const char* path)
{
	struct linux_stat st;
	long r = rsrc_fork_stat(dfd, path, &st, 0);

	return r == 0 ? 1 : r == -ENOENT ? 0 : r;
}

long rsrc_fork_access(int dfd, const char* path, int amode)
{
	long r = rf_has_fork(dfd, path);

	// only the existence of a fork can be asked for: any permission is EPERM, with a fork or without
	if (r == 1)
		return amode == 0 ? 0 : -EPERM;
	return r == 0 ? (amode == 0 ? -ENOENT : -EPERM) : r;
}

long rsrc_fork_unlink(int dfd, const char* path)
{
	long r = rf_has_fork(dfd, path);

	return r == 1 ? -ENOTSUP : r == 0 ? -ENOENT : r;
}

long rsrc_fork_refused(int dfd, const char* path)
{
	struct vchroot_expand_args vc;
	struct linux_stat st;
	long r = rf_resolve(dfd, path, &vc, &st, 0);

	return r == 0 ? -EPERM : r;
}

static struct rf_slot* rf_claim(void)
{
	for (int i = 0; i < RF_MAX; i++)
	{
		int expected = rf_free;
		if (__atomic_compare_exchange_n(&rf_slots[i].state, &expected, rf_writing, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
			return &rf_slots[i];
	}
	return NULL;
}

static void rf_publish(struct rf_slot* s)
{
	__atomic_fetch_add(&rsrc_fork_count, 1, __ATOMIC_RELAXED);
	__atomic_store_n(&s->state, rf_used, __ATOMIC_RELEASE);
}

static void rf_release(struct rf_slot* s)
{
	int expected = rf_used;

	if (__atomic_compare_exchange_n(&s->state, &expected, rf_free, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
	{
		LINUX_SYSCALL(__NR_close, s->base);
		__atomic_fetch_sub(&rsrc_fork_count, 1, __ATOMIC_RELAXED);
	}
}

// The slot of fd, if fd still is that fork
static struct rf_slot* rf_find(int fd)
{
	if (__atomic_load_n(&rsrc_fork_count, __ATOMIC_RELAXED) == 0)
		return NULL;

	for (int i = 0; i < RF_MAX; i++)
	{
		struct rf_slot* s = &rf_slots[i];
		struct linux_stat st;

		if (__atomic_load_n(&s->state, __ATOMIC_ACQUIRE) != rf_used || s->fd != fd)
			continue;
		if (LINUX_SYSCALL(RF_FSTAT, fd, &st) >= 0 && st.st_ino == s->ino)
			return s;
		rf_release(s);
	}
	return NULL;
}

// The size and an FNV-1a sum of what fd holds. 0 or an error.
static long rf_digest(int fd, unsigned long long* size, unsigned long long* sum)
{
	struct linux_stat st;
	unsigned long long h = 0xcbf29ce484222325ull;
	long r = LINUX_SYSCALL(RF_FSTAT, fd, &st);

	if (r < 0)
		return errno_linux_to_bsd(r);
	if ((unsigned long long) st.st_size > 0xffffffffull)
		return -EFBIG;
	if (st.st_size != 0)
	{
		const unsigned char* data = (const unsigned char*) sys_mmap(NULL, (unsigned long) st.st_size, PROT_READ, MAP_SHARED, fd, 0);

		if ((unsigned long) data > (unsigned long) -4096)
			return -ENOMEM;
		for (unsigned long i = 0; i < (unsigned long) st.st_size; i++)
			h = (h ^ data[i]) * 0x100000001b3ull;
		sys_munmap((void*) data, (unsigned long) st.st_size);
	}
	*size = st.st_size;
	*sum = h;
	return 0;
}

static long rf_write_back_from(struct rf_slot* s, int fd)
{
	struct xattr_target t = { s->base, 0, NULL, 0 };
	unsigned long long size, sum;
	long long old;
	long r;

	r = rf_digest(fd, &size, &sum);
	if (r < 0)
		return r;
	if (size == s->size && sum == s->sum)
		return 0;

	old = rf_length(&t);
	// setting a fork never shortens it, so a shorter one is set anew
	if (old >= 0 && (unsigned long long) old > size)
	{
		r = xattr_store_remove(&t, APPLEDOUBLE_RESOURCEFORK_NAME, 0);
		if (r < 0 && r != -ENOATTR)
			return r;
	}
	if (size != 0)
	{
		void* data = (void*) sys_mmap(NULL, (unsigned long) size, PROT_READ, MAP_SHARED, fd, 0);

		if ((unsigned long) data > (unsigned long) -4096)
			return -ENOMEM;
		r = xattr_store_set(&t, APPLEDOUBLE_RESOURCEFORK_NAME, data, (unsigned long) size, 0, 0);
		sys_munmap(data, (unsigned long) size);
		if (r < 0)
			return r;
	}
	s->size = size;
	s->sum = sum;

	// a write to the fork is a modification of the file
	struct linux_utimensat_timespec times[2] = { { 0, RF_UTIME_OMIT }, { 0, RF_UTIME_NOW } };
	LINUX_SYSCALL(__NR_utimensat, s->base, NULL, times, 0);
	return 0;
}

static long rf_write_back(struct rf_slot* s)
{
	char link[48];
	long fd, r;

	if (!s->writable)
		return 0;
	// the program's descriptor may be write-only, which can't be read or mapped: read through one of our own
	__simple_sprintf(link, "/proc/self/fd/%d", s->fd);
	fd = LINUX_SYSCALL(__NR_openat, LINUX_AT_FDCWD, link, LINUX_O_RDONLY | LINUX_O_CLOEXEC | LINUX_O_LARGEFILE, 0);
	if (fd < 0)
		return errno_linux_to_bsd(fd);
	r = rf_write_back_from(s, (int) fd);
	LINUX_SYSCALL(__NR_close, fd);
	return r;
}

// Fills the private file fd with the fork of length bytes
static long rf_fill(int fd, const struct xattr_target* t, unsigned long long length)
{
	long r;

	if (length == 0)
		return 0;
	r = LINUX_SYSCALL(RF_FTRUNCATE, fd, LL_ARG((long long) length));
	if (r < 0)
		return errno_linux_to_bsd(r);

	void* data = (void*) sys_mmap(NULL, (unsigned long) length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if ((unsigned long) data > (unsigned long) -4096)
		return -ENOMEM;
	r = xattr_store_get(t, APPLEDOUBLE_RESOURCEFORK_NAME, data, (unsigned long) length, 0, 0);
	sys_munmap(data, (unsigned long) length);
	return r < 0 ? r : 0;
}

long rsrc_fork_open(int dfd, const char* path, int bsd_flags, int linux_flags)
{
	struct vchroot_expand_args vc;
	struct linux_stat st;
	int writable = (bsd_flags & 3) != BSD_O_RDONLY;
	int base, mfd, fd;
	long long length;
	long r = rf_resolve(dfd, path, &vc, &st, 0);

	if (r != 0)
		return r;
	if (bsd_flags & BSD_O_DIRECTORY)
		return -ENOTDIR;
	if (writable)
	{
		r = __access_as_guest(vc.dfd, vc.path, 2 /* W_OK */);
		if (r < 0)
			return errno_linux_to_bsd(r);
	}

	r = LINUX_SYSCALL(__NR_openat, vc.dfd, vc.path, LINUX_O_RDONLY | LINUX_O_CLOEXEC | LINUX_O_LARGEFILE, 0);
	if (r < 0)
		return errno_linux_to_bsd(r);
	base = darling_internal_fd((int) r);

	struct xattr_target t = { base, 0, NULL, 0 };
	length = rf_length(&t);
	if (length < 0 && !(bsd_flags & BSD_O_CREAT))
	{
		LINUX_SYSCALL(__NR_close, base);
		return -ENOENT;
	}
	if (length >= 0 && (bsd_flags & (BSD_O_CREAT | BSD_O_EXCL)) == (BSD_O_CREAT | BSD_O_EXCL))
	{
		LINUX_SYSCALL(__NR_close, base);
		return -EEXIST;
	}
	// the attribute goes once nothing can fail anymore: an open that fails keeps the fork
	int truncate = writable && (bsd_flags & BSD_O_TRUNC) && length >= 0;
	if (truncate)
		length = 0;

	mfd = (int) LINUX_SYSCALL(__NR_memfd_create, "darling-rsrc-fork", RF_MFD_CLOEXEC);
	if (mfd < 0)
	{
		LINUX_SYSCALL(__NR_close, base);
		return errno_linux_to_bsd(mfd);
	}
	r = rf_fill(mfd, &t, length < 0 ? 0 : (unsigned long long) length);
	if (r < 0)
		goto fail;
	unsigned long long size, sum;
	r = rf_digest(mfd, &size, &sum);
	if (r < 0)
		goto fail;

	// the descriptor the program gets has its access mode, O_APPEND and O_CLOEXEC, and the number open() chose
	{
		char link[48];

		__simple_sprintf(link, "/proc/self/fd/%d", mfd);
		r = LINUX_SYSCALL(__NR_openat, LINUX_AT_FDCWD, link,
				linux_flags & ~(LINUX_O_CREAT | LINUX_O_EXCL | LINUX_O_TRUNC | LINUX_O_NOFOLLOW), 0);
		if (r < 0)
		{
			r = errno_linux_to_bsd(r);
			goto fail;
		}
		fd = (int) r;
		r = LINUX_SYSCALL(__NR_dup3, fd, mfd, linux_flags & LINUX_O_CLOEXEC);
		LINUX_SYSCALL(__NR_close, fd);
		if (r < 0)
		{
			r = errno_linux_to_bsd(r);
			goto fail;
		}
	}

	r = LINUX_SYSCALL(RF_FSTAT, mfd, &st);
	struct rf_slot* slot = r < 0 ? NULL : rf_claim();
	if (slot == NULL)
	{
		r = r < 0 ? errno_linux_to_bsd(r) : -ENFILE;
		goto fail;
	}
	if (truncate)
		xattr_store_remove(&t, APPLEDOUBLE_RESOURCEFORK_NAME, 0);
	slot->fd = mfd;
	slot->base = base;
	slot->writable = writable;
	slot->ino = st.st_ino;
	slot->size = size;
	slot->sum = sum;
	rf_publish(slot);
	return nofile_limit_check_new(mfd);

fail:
	LINUX_SYSCALL(__NR_close, mfd);
	LINUX_SYSCALL(__NR_close, base);
	return r;
}

long rsrc_fork_sync(int fd)
{
	struct rf_slot* s = rf_find(fd);

	return s ? rf_write_back(s) : 0;
}

long rsrc_fork_close(int fd)
{
	struct rf_slot* s = rf_find(fd);
	long r;

	if (s == NULL)
		return 0;
	r = rf_write_back(s);
	rf_release(s);
	return r;
}

void rsrc_fork_dup(int oldfd, int newfd)
{
	struct rf_slot* s = rf_find(oldfd);
	struct rf_slot* n;
	long base;

	if (s == NULL || oldfd == newfd || (n = rf_claim()) == NULL)
		return;
	base = LINUX_SYSCALL(__NR_fcntl, s->base, DARLING_LINUX_F_DUPFD_CLOEXEC, DARLING_INTERNAL_FD_BASE);
	if (base < 0)
	{
		__atomic_store_n(&n->state, rf_free, __ATOMIC_RELEASE);
		return;
	}
	n->fd = newfd;
	n->base = (int) base;
	n->writable = s->writable;
	n->ino = s->ino;
	n->size = s->size;
	n->sum = s->sum;
	rf_publish(n);
}

void rsrc_fork_flush_all(void)
{
	if (__atomic_load_n(&rsrc_fork_count, __ATOMIC_RELAXED) == 0)
		return;
	for (int i = 0; i < RF_MAX; i++)
	{
		if (__atomic_load_n(&rf_slots[i].state, __ATOMIC_ACQUIRE) == rf_used && rf_find(rf_slots[i].fd) == &rf_slots[i])
			rf_write_back(&rf_slots[i]);
	}
}

int rsrc_fork_is(int fd)
{
	return rf_find(fd) != NULL;
}

int rsrc_fork_fstat(int fd, struct linux_stat* st)
{
	struct rf_slot* s = rf_find(fd);
	unsigned long long size;

	if (s == NULL)
		return 0;
	size = st->st_size;
	if (LINUX_SYSCALL(RF_FSTAT, s->base, st) < 0)
		return 0;
	rf_set_size(st, size);
	return 1;
}

int rsrc_fork_getpath(int fd, char* out, unsigned long size, long* result)
{
	struct rf_slot* s = rf_find(fd);
	unsigned long len = 0;

	if (s == NULL)
		return 0;
	*result = fdpath(s->base, out, size);
	if (*result < 0)
		return 1;
	while (len < size && out[len] != '\0')
		len++;
	if (len + sizeof(rf_suffix) > size)
		*result = -LINUX_ENOSPC;
	else
		__builtin_memcpy(out + len, rf_suffix, sizeof(rf_suffix));
	return 1;
}
