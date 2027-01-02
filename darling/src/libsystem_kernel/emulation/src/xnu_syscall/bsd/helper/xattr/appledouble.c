/*
 * Copyright (C) 2026 Lubos Dolezel
 *
 * The AppleDouble file layout, its constants and the template of an empty
 * resource fork below follow the description in bsd/vfs/vfs_xattr.c of xnu,
 * which carries this notice:
 *
 * Copyright (c) 2004-2012 Apple Inc. All rights reserved.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_START@
 *
 * This file contains Original Code and/or Modifications of Original Code
 * as defined in and that are subject to the Apple Public Source License
 * Version 2.0 (the 'License'). You may not use this file except in
 * compliance with the License. The rights granted to you under the License
 * may not be used to create, or enable the creation or redistribution of,
 * unlawful or unlicensed copies of an Apple operating system, or to
 * circumvent, violate, or enable the circumvention or violation of, any
 * terms of an Apple operating system software license agreement.
 *
 * Please obtain a copy of the License at
 * http://www.opensource.apple.com/apsl/ and read it before using this file.
 *
 * The Original Code and all software distributed under the License are
 * distributed on an 'AS IS' basis, WITHOUT WARRANTY OF ANY KIND, EITHER
 * EXPRESS OR IMPLIED, AND APPLE HEREBY DISCLAIMS ALL SUCH WARRANTIES,
 * INCLUDING WITHOUT LIMITATION, ANY WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE, QUIET ENJOYMENT OR NON-INFRINGEMENT.
 * Please see the License for the specific language governing rights and
 * limitations under the License.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_END@
 */

/*
 * A file in the AppleDouble format (RFC 1740, version 2) as macOS writes it for
 * extended attributes:
 *
 *   header      magic 0x00051607, version 0x00020000, 16 filler bytes, entry count (2), all big-endian
 *   entry 0     Finder Info (id 9), offset 50, covering everything up to the resource fork
 *   entry 1     Resource Fork (id 2), last
 *   at 50       the 32 bytes of Finder Info, 2 padding bytes
 *   at 84       the attribute header: 'ATTR', a tag, the end of the attribute area, the start and the length of the
 *               attribute data, 12 reserved bytes, flags, the attribute count
 *   at 120      the attribute entries (offset and length of the data, flags, name length, NUL-terminated name,
 *               padded to four bytes), then the data of all attributes back to back
 *   at the end  the resource fork
 *
 * The attribute area is a multiple of 4096 bytes minus the 286 bytes of an empty resource fork, so a file with
 * a few small attributes is one 4096-byte block with the empty resource fork template at its end; this module
 * always writes that layout. Its reader is more tolerant: it uses the entries by their type and takes the
 * attributes from a file in the layout above only.
 *
 * Every change writes a complete new file next to the old one and renames it over the old one, so a reader
 * (which reads the whole file) sees either the old or the new file. Writers of one directory take turns through
 * a lock on the directory. The resource fork is the exception, as in xnu: a write into a fork the file already
 * has goes where the fork is (it is last, so it can grow at the end of the file) and then changes its length in
 * the header, and a read of the fork reads only the part that is asked for. A fork that is written in pieces
 * (an extractor appending compressed data at increasing positions) then costs what is written, where a new file
 * per piece costs the square of the fork's size.
 *
 * What macOS does that this follows (black-box observation on macOS 26.7.3 and 10.14.4, a FAT volume, tier 2):
 * the "._" files are ordinary files in directory listings (not hidden); removing the last attribute removes the
 * file; the attributes are listed Finder Info first, then the resource fork, then the others; a Finder Info of
 * all zeroes and an empty resource fork are not attributes.
 *
 * Whose file a "._" file is: on a volume with native extended attributes macOS does not use AppleDouble files, so
 * there a "._" file may well be a file of its own (an archive made by COPYFILE_PACK, a copy from a FAT volume).
 * The sidecars Darling writes on such a file system, for what the host cannot keep, are told apart by their
 * filler ("Darling overflow" where macOS writes "Mac OS X        "). A file without it is still read, because
 * sidecars written before the filler existed hold data, but nothing takes content away from it: removing an
 * attribute that only it has is EPERM, and unlink, rmdir and a rename onto its file's name leave it in place.
 * A rename of its file takes it along. An attribute that does not fit the host starts Darling's own sidecar with
 * what the "._" file has; a "._" file with Darling's filler is then removed, any other stays. On a file system
 * without user attributes every AppleDouble file is the sidecar.
 *
 * Beside native attributes the sidecar is Darling's storage and has no counterpart on macOS, where the file system
 * keeps all attributes: it has a name of its own and does not exist for the guest (see appledouble.h). The name is
 * not "._<name>" because the guest may create that file for a file that has attributes, as it can on APFS. Sidecars
 * that earlier versions wrote as "._<name>" are read, and move to the new name with the next change. The file is
 * marked with a host attribute before its sidecar is written; if the attribute block of the file is full, the largest
 * attribute moves to the sidecar to make room.
 *
 * What is decided here and is a guess (the VFS of macOS does these on a volume without native attributes, the
 * details below are not observed): unlink and rmdir remove the sidecar of the name, and rename moves it (and
 * removes the one of a replaced file when the renamed file has none), but only a file that starts like an
 * AppleDouble file is touched (and only Darling's own is removed or replaced, see above), and the sidecar of a
 * file that has another hard link stays; a rename that swaps two names leaves the sidecars where they are; a "._"
 * file that is left over from a deleted file is not removed when a new file takes its name; chmod and chown do not
 * reach the sidecar, which gets the permissions of the file when it is written (and the owner of the writer); an
 * AppleDouble file written by another tool with entries other than Finder Info and the resource fork loses them
 * when Darling rewrites it.
 */

#include <darling/emulation/xnu_syscall/bsd/helper/xattr/appledouble.h>
#include <darling/emulation/xnu_syscall/bsd/impl/xattr/xattr_utils.h>

#include <sys/stat.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/impl/mman/mman.h>

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;

// the filler of a sidecar written beside native attributes, 16 bytes without a NUL
static const char kOverflowTag[16] = "Darling overflow";

#define AD_TAG_OFFSET       8
#define AD_HEAD_SIZE        (AD_TAG_OFFSET + sizeof(kOverflowTag))
#define AD_MAGIC            0x00051607u
#define AD_VERSION          0x00020000u
#define AD_ID_RESOURCE      2
#define AD_ID_FINDERINFO    9
#define AD_HEADER_SIZE      26
#define AD_ENTRY_SIZE       12
#define AD_FINFO_OFFSET     50
#define AD_FINFO_SIZE       32
#define AD_ATTR_HDR_OFFSET  84
#define AD_ATTR_ENTRIES     120
#define AD_ATTR_MAGIC       0x41545452u
#define AD_BLOCK            4096u
#define AD_EMPTY_RSRC_SIZE  286u
#define AD_MAX_ENTRIES_END  65536u
#define AD_MAX_VALUE        0x7fffffffu
#define AD_PATH_MAX         4128
// Path buffers are sized by the path they are made from, not by the longest one: the stack of a thread or of a signal
// handler can be small. The 48 bytes are what the names made from a path add to it.
#define AD_ROOM(path)       (ad_strlen(path) + 48)

#define AD_ATTR_ENTRY_LEN(namelen) ((11u + (namelen) + 3u) & ~3u)

#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_NB 4

#ifdef __NR_newfstatat
#	define AD_STATAT __NR_newfstatat
#else
#	define AD_STATAT __NR_fstatat64
#endif
#ifdef __NR_fstat64
#	define AD_FSTAT __NR_fstat64
#else
#	define AD_FSTAT __NR_fstat
#endif

#define AD_OPEN_RDONLY (LINUX_O_RDONLY | LINUX_O_CLOEXEC | LINUX_O_NOFOLLOW)

static const char kEmptyRsrcTag[] = "This resource fork intentionally left blank   ";

struct ad_attr
{
	const u8* name;
	u32 namelen; // with the NUL
	const u8* data;
	u32 len;
};

struct ad_image
{
	u8* data;
	unsigned long size;
	unsigned long mapsize;
	// not a sidecar Darling may take content away from (see ad_is_own)
	int foreign;
};

struct ad_view
{
	const u8* img;
	unsigned long size;
	const u8* finfo;       // NULL if absent or all zeroes
	const u8* rsrc;        // NULL if absent, empty or the placeholder of an empty fork
	unsigned long rsrc_len;
	int canonical;         // the attribute table below is valid
	u32 nattrs;
	u32 first_entry;       // file offset of the first attribute entry
};

struct ad_model
{
	const u8* finfo;
	const u8* rsrc;
	unsigned long rsrc_len;
	struct ad_attr* attrs;
	u32 nattrs;
};

static u32 ad_be16(const u8* p)
{
	return ((u32) p[0] << 8) | p[1];
}

static u32 ad_be32(const u8* p)
{
	return ((u32) p[0] << 24) | ((u32) p[1] << 16) | ((u32) p[2] << 8) | p[3];
}

static void ad_put16(u8* p, u32 v)
{
	p[0] = (u8) (v >> 8);
	p[1] = (u8) v;
}

static void ad_put32(u8* p, u32 v)
{
	p[0] = (u8) (v >> 24);
	p[1] = (u8) (v >> 16);
	p[2] = (u8) (v >> 8);
	p[3] = (u8) v;
}

static unsigned long ad_strlen(const char* s)
{
	unsigned long n = 0;
	while (s[n] != '\0')
		n++;
	return n;
}

static int ad_name_eq(const u8* a, u32 alen_with_nul, const char* b)
{
	unsigned long blen = ad_strlen(b) + 1;
	unsigned long i;

	if (alen_with_nul != blen)
		return 0;
	for (i = 0; i < blen; i++)
	{
		if (a[i] != (u8) b[i])
			return 0;
	}
	return 1;
}

static int ad_is_zero(const u8* p, unsigned long n)
{
	unsigned long i;
	for (i = 0; i < n; i++)
	{
		if (p[i] != 0)
			return 0;
	}
	return 1;
}

static u8* ad_alloc(unsigned long size)
{
	// not malloc: libsystem_kernel sits below libc
	u8* p = (u8*) sys_mmap(NULL, size ? size : 1, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	if ((unsigned long) p > (unsigned long) -4096)
		return NULL;
	return p;
}

static void ad_free(void* p, unsigned long size)
{
	if (p != NULL)
		sys_munmap(p, size ? size : 1);
}

static long ad_err(long linux_ret)
{
	return errno_linux_xattr_to_bsd((int) linux_ret);
}

/*
 * Names. The sidecar of "dir/name" is "dir/._name"; a file whose own name starts with "._" has none (it
 * is a sidecar or at least looks like one), and neither have "." and "..".
 *   side: the sidecar, tmp: the name its new contents are written under, dir: the directory (for the lock)
 */
static int ad_names(const char* path, char* side, char* tmp, char* dir)
{
	unsigned long len = ad_strlen(path), i, baselen, n;
	long pid;

	while (len > 1 && path[len - 1] == '/')
		len--;
	if (len == 0 || (len == 1 && path[0] == '/'))
		return -1;

	i = len;
	while (i > 0 && path[i - 1] != '/')
		i--;
	baselen = len - i;

	if (baselen == 0 || baselen > 252)
		return -1;
	if (path[i] == '.' && (baselen == 1 || (baselen == 2 && path[i + 1] == '.')))
		return -1;
	if (baselen >= 2 && path[i] == '.' && path[i + 1] == '_')
		return -1;
	if (len + 32 >= AD_PATH_MAX)
		return -1;

	if (i == 0)
	{
		dir[0] = '.';
		dir[1] = '\0';
	}
	else
	{
		for (n = 0; n < i; n++)
			dir[n] = path[n];
		dir[i] = '\0';
	}

	for (n = 0; n < i; n++)
		side[n] = path[n];
	side[i] = '.';
	side[i + 1] = '_';
	for (n = 0; n < baselen; n++)
		side[i + 2 + n] = path[i + n];
	side[i + 2 + baselen] = '\0';

	// one writer at a time per directory (see ad_update), so the process id makes the name unique
	for (n = 0; n < i; n++)
		tmp[n] = path[n];
	{
		static const char prefix[] = ".appledouble-new-";
		char digits[16];
		int nd = 0;

		for (n = 0; n < sizeof(prefix) - 1; n++)
			tmp[i + n] = prefix[n];
		n = i + sizeof(prefix) - 1;
		pid = LINUX_SYSCALL(__NR_getpid);
		if (pid < 0)
			pid = 0;
		do
		{
			digits[nd++] = (char) ('0' + pid % 10);
			pid /= 10;
		} while (pid > 0);
		while (nd > 0)
			tmp[n++] = digits[--nd];
		tmp[n] = '\0';
	}
	return 0;
}

// Whether the file system of the open file takes user attributes
static int ad_has_native_attributes(long fd)
{
	return LINUX_SYSCALL(__NR_fgetxattr, (int) fd, "user.darling.probe", NULL, 0) != -LINUX_EOPNOTSUPP;
}

// Whether the "._" file open as `fd`, which begins with `head`, is Darling's to change and remove
static int ad_is_own(long fd, const u8* head, unsigned long len)
{
	if (len >= AD_HEAD_SIZE && !__builtin_memcmp(head + AD_TAG_OFFSET, kOverflowTag, sizeof(kOverflowTag)))
		return 1;
	return !ad_has_native_attributes(fd);
}

/*
 * Darling's own sidecar (see appledouble.h)
 */

#define AD_PREFIX_LEN 5

// "<dir>.~da.<name>" or "<dir>.~dn.<name>" for "<dir><name>". -1 if there is none.
static int ad_store_name_of(const char* path, char kind, char* out)
{
	unsigned long len = ad_strlen(path), i, n;

	while (len > 1 && path[len - 1] == '/')
		len--;
	i = len;
	while (i > 0 && path[i - 1] != '/')
		i--;
	if (len == i || len - i > 255 - AD_PREFIX_LEN || len + AD_PREFIX_LEN >= AD_PATH_MAX)
		return -1;
	if (path[i] == '.' && (len - i == 1 || (len - i == 2 && path[i + 1] == '.')))
		return -1;
	if (len - i >= 2 && path[i] == '.' && path[i + 1] == '_')
		return -1;
	for (n = 0; n < i; n++)
		out[n] = path[n];
	out[i] = '.';
	out[i + 1] = '~';
	out[i + 2] = 'd';
	out[i + 3] = kind;
	out[i + 4] = '.';
	for (n = i; n < len; n++)
		out[n + AD_PREFIX_LEN] = path[n];
	out[len + AD_PREFIX_LEN] = '\0';
	return 0;
}

// The host calls for extended attributes take no directory descriptor
static const char* ad_host_path(int dfd, const char* path, char* buf)
{
	char digits[12];
	unsigned long n = 0, i;
	int nd = 0, fd = dfd;
	static const char proc[] = "/proc/self/fd/";

	if (path[0] == '/' || dfd == LINUX_AT_FDCWD || dfd < 0)
		return path;
	for (i = 0; i < sizeof(proc) - 1; i++)
		buf[n++] = proc[i];
	do
	{
		digits[nd++] = (char) ('0' + fd % 10);
		fd /= 10;
	} while (fd > 0);
	while (nd > 0)
		buf[n++] = digits[--nd];
	buf[n++] = '/';
	for (i = 0; path[i] != '\0' && n < AD_PATH_MAX - 1; i++)
		buf[n++] = path[i];
	buf[n] = '\0';
	return buf;
}

/*
 * Writers of the sidecars of one directory take turns through a lock on it, and so do rename and unlink of a marked
 * file, which move or remove a sidecar. The wait is bounded: an application may lock directories itself, and a signal
 * handler may interrupt the holder in its own thread.
 */
static long ad_lock(int dfd, const char* dir, int how, int milliseconds)
{
	long fd = LINUX_SYSCALL(__NR_openat, dfd, dir, LINUX_O_RDONLY | LINUX_O_CLOEXEC | LINUX_O_DIRECTORY, 0);
	int i;

	if (fd < 0)
		return -1;
	for (i = 0; i < milliseconds; i++)
	{
		long r = LINUX_SYSCALL(__NR_flock, (int) fd, how | LOCK_NB);
		long pause[2] = { 0, 1000000 }; // struct timespec: one millisecond

		if (r != -LINUX_EAGAIN && r != -LINUX_EINTR)
			break;
		LINUX_SYSCALL(__NR_nanosleep, pause, NULL);
	}
	return fd;
}

// The directory of `path` into `dir`, which has room for the path and two bytes more
static void ad_directory_of(const char* path, char* dir)
{
	unsigned long len = ad_strlen(path), n;

	while (len > 1 && path[len - 1] == '/')
		len--;
	while (len > 0 && path[len - 1] != '/')
		len--;
	for (n = 0; n < len; n++)
		dir[n] = path[n];
	if (len == 0)
		dir[len++] = '.';
	dir[len] = '\0';
}

static long ad_lock_directory_of(int dfd, const char* path)
{
	char dir[AD_ROOM(path)];

	ad_directory_of(path, dir);
	return ad_lock(dfd, dir, LOCK_EX, 2000);
}

void appledouble_unlock(struct appledouble_locks* locks)
{
	int i;

	for (i = 0; i < 2; i++)
	{
		if (locks->fd[i] >= 0)
			LINUX_SYSCALL(__NR_close, (int) locks->fd[i]);
		locks->fd[i] = -1;
	}
}

// Locks the directories of the two paths, once if they are one, always in the same order
static void ad_lock_both(int olddfd, const char* oldpath, int newdfd, const char* newpath,
		struct appledouble_locks* locks)
{
	char olddir[AD_ROOM(oldpath)], newdir[AD_ROOM(newpath)];
	struct linux_stat a, b;

	ad_directory_of(oldpath, olddir);
	ad_directory_of(newpath, newdir);
	if (LINUX_SYSCALL(AD_STATAT, olddfd, olddir, &a, 0) < 0 || LINUX_SYSCALL(AD_STATAT, newdfd, newdir, &b, 0) < 0)
		return;
	if (a.st_dev == b.st_dev && a.st_ino == b.st_ino)
		locks->fd[0] = ad_lock(olddfd, olddir, LOCK_EX, 2000);
	else if (a.st_dev < b.st_dev || (a.st_dev == b.st_dev && a.st_ino < b.st_ino))
	{
		locks->fd[0] = ad_lock(olddfd, olddir, LOCK_EX, 2000);
		locks->fd[1] = ad_lock(newdfd, newdir, LOCK_EX, 2000);
	}
	else
	{
		locks->fd[1] = ad_lock(newdfd, newdir, LOCK_EX, 2000);
		locks->fd[0] = ad_lock(olddfd, olddir, LOCK_EX, 2000);
	}
}

static __attribute__((noinline)) int ad_marked(int dfd, const char* path)
{
	char buf[AD_ROOM(path)];
	long r = LINUX_SYSCALL(__NR_lgetxattr, ad_host_path(dfd, path, buf), APPLEDOUBLE_MARK, NULL, 0);

	// reading the attributes of a file needs read access to it; the filler of the sidecar has to tell then
	return r >= 0 || r == -LINUX_EACCES;
}

// Whether the file system of the directory takes user attributes
static int ad_native_directory(int dfd, const char* dir)
{
	char buf[AD_ROOM(dir)];

	return LINUX_SYSCALL(__NR_getxattr, ad_host_path(dfd, dir, buf), "user.darling.probe", NULL, 0) != -LINUX_EOPNOTSUPP;
}

// Whether the file is there and has Darling's filler
static int ad_has_filler(int dfd, const char* file)
{
	u8 head[AD_HEAD_SIZE];
	struct linux_stat st;
	long fd, r;
	int ok = 0;

	fd = LINUX_SYSCALL(__NR_openat, dfd, file, AD_OPEN_RDONLY | LINUX_O_NONBLOCK, 0);
	if (fd < 0)
		return 0;
	if (LINUX_SYSCALL(AD_FSTAT, (int) fd, &st) >= 0 && S_ISREG(st.st_mode))
	{
		r = LINUX_SYSCALL(__NR_read, (int) fd, head, sizeof(head));
		ok = r == (long) sizeof(head) && ad_be32(head) == AD_MAGIC &&
				!__builtin_memcmp(head + AD_TAG_OFFSET, kOverflowTag, sizeof(kOverflowTag));
	}
	LINUX_SYSCALL(__NR_close, (int) fd);
	return ok;
}

// Whether `path` has a sidecar of Darling's own, and its name
static int ad_store_of(int dfd, const char* path, char* store)
{
	return ad_store_name_of(path, 'a', store) == 0 && ad_marked(dfd, path) && ad_has_filler(dfd, store);
}

// Whether `path`, whose last component is a store name, belongs to a marked file
static __attribute__((noinline)) int ad_companion_marked(int dfd, const char* path)
{
	unsigned long len = ad_strlen(path), i, n;

	i = len;
	while (i > 0 && path[i - 1] != '/')
		i--;
	if (len - i <= AD_PREFIX_LEN || len >= AD_PATH_MAX || !appledouble_store_name(path + i))
		return 0;

	// the file it belongs to: the path without the prefix of the name
	char companion[len + 1];

	for (n = 0; n < i; n++)
		companion[n] = path[n];
	for (n = i + AD_PREFIX_LEN; n <= len; n++)
		companion[n - AD_PREFIX_LEN] = path[n];
	return ad_marked(dfd, companion);
}

// Whether it is the sidecar of a marked file. Not inlined, like what it calls: every lookup goes through
// appledouble_hidden(), which has to stay without a stack frame of its own.
static __attribute__((noinline)) int ad_is_store(int dfd, const char* path)
{
	return ad_companion_marked(dfd, path) && ad_has_filler(dfd, path);
}

// An entry of a directory with a store name. While a writer replaces a sidecar or a rename moves it, there are
// moments at which it does not look like one: with the lock of the directory taken, it does or is gone.
static __attribute__((noinline)) int ad_entry_hidden(int dirfd, const char* name)
{
	struct linux_stat st;
	long fd;

	if (ad_is_store(dirfd, name))
		return 1;
	// gone since the directory was read
	if (LINUX_SYSCALL(AD_STATAT, dirfd, name, &st, LINUX_AT_SYMLINK_NOFOLLOW) == -LINUX_ENOENT)
		return 1;
	if (!ad_has_filler(dirfd, name) && !ad_companion_marked(dirfd, name))
		return 0;
	fd = ad_lock(dirfd, ".", LOCK_SH, 2000);
	if (fd >= 0)
		LINUX_SYSCALL(__NR_close, (int) fd);
	return LINUX_SYSCALL(AD_STATAT, dirfd, name, &st, LINUX_AT_SYMLINK_NOFOLLOW) == -LINUX_ENOENT ||
			ad_is_store(dirfd, name);
}

int appledouble_hidden(int dfd, const char* path)
{
	const char* name = path + ad_strlen(path);

	while (name > path && name[-1] != '/')
		name--;
	return appledouble_store_name(name) && ad_is_store(dfd, path);
}

int appledouble_entry_hidden(int dirfd, const char* name)
{
	return appledouble_store_name(name) && ad_entry_hidden(dirfd, name);
}

// The sidecar that holds the attributes of `path`: Darling's own, else "._<name>". 1 for the former, 0 for the
// latter, -1 if the file can have neither.
// `wait`: for a reader. A marked file without its sidecar may be in the middle of a rename.
static int ad_pick(int dfd, const char* path, char* side, char* tmp, char* dir, int wait)
{
	if (ad_names(path, side, tmp, dir) < 0)
		return -1;
	if (!ad_marked(dfd, path))
		return 0;
	if (ad_store_name_of(path, 'a', side) == 0)
	{
		if (ad_has_filler(dfd, side))
			return 1;
		if (wait)
		{
			long fd = ad_lock(dfd, dir, LOCK_SH, 2000);

			if (fd >= 0)
				LINUX_SYSCALL(__NR_close, (int) fd);
			if (ad_has_filler(dfd, side))
				return 1;
		}
	}
	ad_names(path, side, tmp, dir);
	return 0;
}

/*
 * Reading
 */

// 0 and the file contents, -ENOENT if there is no sidecar, another error if it cannot be read
static long ad_load(int dfd, const char* side, struct ad_image* im)
{
	struct linux_stat st;
	long fd, r;
	unsigned long done = 0;

	im->data = NULL;
	im->size = 0;
	im->mapsize = 0;
	im->foreign = 0;

	fd = LINUX_SYSCALL(__NR_openat, dfd, side, AD_OPEN_RDONLY, 0);
	if (fd < 0)
	{
		// a symbolic link in the way (ELOOP), something that is not a directory (ENOTDIR) or a name that is
		// too long all mean that nothing is stored here
		if (fd == -LINUX_ENOENT || fd == -LINUX_ELOOP || fd == -LINUX_ENOTDIR || fd == -36 /* ENAMETOOLONG */)
			return -ENOENT;
		return ad_err(fd);
	}

	r = LINUX_SYSCALL(AD_FSTAT, (int) fd, &st);
	if (r < 0 || !S_ISREG(st.st_mode) || st.st_size < 0 || (u64) st.st_size > 0xffffffffull)
	{
		LINUX_SYSCALL(__NR_close, (int) fd);
		return r < 0 ? ad_err(r) : -ENOENT;
	}

	im->size = (unsigned long) st.st_size;
	if (im->size != 0)
	{
		im->mapsize = im->size;
		im->data = ad_alloc(im->mapsize);
		if (im->data == NULL)
		{
			LINUX_SYSCALL(__NR_close, (int) fd);
			im->size = im->mapsize = 0;
			return -ENOMEM;
		}
		while (done < im->size)
		{
			r = LINUX_SYSCALL(__NR_read, (int) fd, im->data + done, im->size - done);
			if (r == -LINUX_EINTR)
				continue;
			if (r <= 0)
				break;
			done += (unsigned long) r;
		}
		// the file shrank while it was read: only what was read is there
		im->size = done;
	}
	im->foreign = !ad_is_own(fd, im->data, im->size);
	LINUX_SYSCALL(__NR_close, (int) fd);
	return 0;
}

static void ad_release(struct ad_image* im)
{
	ad_free(im->data, im->mapsize);
	im->data = NULL;
	im->size = im->mapsize = 0;
}

// Checks an AppleDouble file and finds what is in it. 0, or -1 if it is not a (valid) AppleDouble file.
static int ad_parse(const u8* img, unsigned long size, struct ad_view* v)
{
	u32 n, i, j, hdr_end, type[15], off[15], len[15];

	__builtin_memset(v, 0, sizeof(*v));
	v->img = img;
	v->size = size;

	if (size < AD_HEADER_SIZE || ad_be32(img) != AD_MAGIC || ad_be32(img + 4) != AD_VERSION)
		return -1;
	n = ad_be16(img + 24);
	if (n < 1 || n > 15)
		return -1;
	hdr_end = AD_HEADER_SIZE + n * AD_ENTRY_SIZE;
	if (size < hdr_end)
		return -1;

	for (i = 0; i < n; i++)
	{
		const u8* e = img + AD_HEADER_SIZE + i * AD_ENTRY_SIZE;
		u32 end;

		type[i] = ad_be32(e);
		off[i] = ad_be32(e + 4);
		len[i] = ad_be32(e + 8);
		end = off[i] + len[i];

		// the entry must not start inside the header, wrap around, end beyond the file or overlap an earlier entry
		if (off[i] < hdr_end || end < off[i] || end > size)
			return -1;
		for (j = 0; j < i; j++)
		{
			if (end > off[j] && off[j] + len[j] > off[i])
				return -1;
		}
	}

	for (i = 0; i < n; i++)
	{
		if (type[i] == AD_ID_FINDERINFO && v->finfo == NULL && len[i] >= AD_FINFO_SIZE)
		{
			if (!ad_is_zero(img + off[i], AD_FINFO_SIZE))
				v->finfo = img + off[i];
		}
		else if (type[i] == AD_ID_RESOURCE && v->rsrc == NULL && len[i] != 0)
		{
			// the placeholder that is written when attributes exist but the resource fork does not
			if (len[i] == AD_EMPTY_RSRC_SIZE &&
					!__builtin_memcmp(img + off[i] + 16, kEmptyRsrcTag, sizeof(kEmptyRsrcTag)))
				continue;
			v->rsrc = img + off[i];
			v->rsrc_len = len[i];
		}
	}

	// the layout that carries attributes: Finder Info first at its usual place, the resource fork last, and
	// an attribute header inside the Finder Info
	if (n == 2 && type[0] == AD_ID_FINDERINFO && off[0] == AD_FINFO_OFFSET && type[1] == AD_ID_RESOURCE &&
			len[0] >= AD_ATTR_ENTRIES - AD_FINFO_OFFSET && ad_be32(img + AD_ATTR_HDR_OFFSET) == AD_ATTR_MAGIC)
	{
		u32 area_end = off[0] + len[0];
		u32 data_start = ad_be32(img + 96), data_len = ad_be32(img + 100), count = ad_be16(img + 118);
		u32 cursor = AD_ATTR_ENTRIES, k;

		if (data_start < AD_ATTR_ENTRIES || data_start > area_end || data_start + data_len < data_start ||
				data_start + data_len > size)
			return 0;
		for (k = 0; k < count; k++)
		{
			u32 namelen, entry_len, doff, dlen;

			if (cursor + 11 > data_start)
				return 0;
			doff = ad_be32(img + cursor);
			dlen = ad_be32(img + cursor + 4);
			namelen = img[cursor + 10];
			entry_len = AD_ATTR_ENTRY_LEN(namelen);
			if (namelen == 0 || cursor + entry_len > data_start || img[cursor + 10 + namelen] != 0 ||
					doff < data_start || doff + dlen < doff || doff + dlen > data_start + data_len)
				return 0;
			cursor += entry_len;
		}
		v->canonical = 1;
		v->nattrs = count;
		v->first_entry = AD_ATTR_ENTRIES;
	}
	return 0;
}

// Whether the file has entries that rewriting it would drop
static int ad_has_other_entries(const struct ad_view* v)
{
	u32 i, n = ad_be16(v->img + 24);

	for (i = 0; i < n; i++)
	{
		u32 type = ad_be32(v->img + AD_HEADER_SIZE + i * AD_ENTRY_SIZE);

		if (type != AD_ID_FINDERINFO && type != AD_ID_RESOURCE)
			return 1;
	}
	return 0;
}

static void ad_attr_at(const struct ad_view* v, u32* cursor, struct ad_attr* a)
{
	const u8* e = v->img + *cursor;

	a->len = ad_be32(e + 4);
	a->data = v->img + ad_be32(e);
	a->namelen = e[10];
	a->name = e + 11;
	*cursor += AD_ATTR_ENTRY_LEN(a->namelen);
}

// Loads and checks the sidecar of a file. `im` is to be released with ad_release when 0 is returned.
static long ad_open(int dfd, const char* path, struct ad_image* im, struct ad_view* v)
{
	char side[AD_ROOM(path)], tmp[AD_ROOM(path)], dir[AD_ROOM(path)];
	long r;

	if (ad_pick(dfd, path, side, tmp, dir, 1) < 0)
		return -ENOATTR;
	r = ad_load(dfd, side, im);
	if (r == -ENOENT)
		return -ENOATTR;
	if (r < 0)
		return r;
	if (ad_parse(im->data, im->size, v) < 0)
	{
		ad_release(im);
		return -ENOATTR;
	}
	return 0;
}

static int ad_is_finfo(const char* name)
{
	return ad_name_eq((const u8*) name, (u32) ad_strlen(name) + 1, APPLEDOUBLE_FINDERINFO_NAME);
}

static int ad_is_rsrc(const char* name)
{
	return ad_name_eq((const u8*) name, (u32) ad_strlen(name) + 1, APPLEDOUBLE_RESOURCEFORK_NAME);
}

/*
 * The resource fork where it is in the file
 */

struct ad_fork
{
	u32 off;        // where the fork starts in the file
	u32 len;        // 0 for the placeholder of an empty fork
	u32 len_at;     // where its length is in the header
	int last;       // nothing follows it: it ends where the file ends
};

static long ad_pread(int fd, void* buf, unsigned long size, u64 off)
{
	unsigned long done = 0;
	long r;

	while (done < size)
	{
		r = LINUX_SYSCALL(__NR_pread64, fd, (u8*) buf + done, size - done, LL_ARG((long long) (off + done)));
		if (r == -LINUX_EINTR)
			continue;
		if (r < 0)
			return r;
		if (r == 0)
			break;
		done += (unsigned long) r;
	}
	return (long) done;
}

static long ad_pwrite(int fd, const void* buf, unsigned long size, u64 off)
{
	unsigned long done = 0;
	long r;

	while (done < size)
	{
		r = LINUX_SYSCALL(__NR_pwrite64, fd, (const u8*) buf + done, size - done, LL_ARG((long long) (off + done)));
		if (r == -LINUX_EINTR)
			continue;
		if (r <= 0)
			return r == 0 ? -LINUX_ENOSPC : r;
		done += (unsigned long) r;
	}
	return 0;
}

// The resource fork of an open sidecar, from its header and with the checks of ad_parse on the entries. 0, or -1 if
// the file is not a valid AppleDouble file or has no resource fork entry.
static int ad_fork_find(int fd, struct ad_fork* f)
{
	u8 hdr[AD_HEADER_SIZE + 15 * AD_ENTRY_SIZE], tag[sizeof(kEmptyRsrcTag)];
	struct linux_stat st;
	u32 n, i, j, hdr_end, off[15], len[15];
	u64 size;
	long r;
	int found = -1;

	if (LINUX_SYSCALL(AD_FSTAT, fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
			(u64) st.st_size > 0xffffffffull)
		return -1;
	size = (u64) st.st_size;
	r = ad_pread(fd, hdr, sizeof(hdr), 0);
	if (r < AD_HEADER_SIZE || ad_be32(hdr) != AD_MAGIC || ad_be32(hdr + 4) != AD_VERSION)
		return -1;
	n = ad_be16(hdr + 24);
	hdr_end = AD_HEADER_SIZE + n * AD_ENTRY_SIZE;
	if (n < 1 || n > 15 || (u64) r < hdr_end || size < hdr_end)
		return -1;

	for (i = 0; i < n; i++)
	{
		const u8* e = hdr + AD_HEADER_SIZE + i * AD_ENTRY_SIZE;
		u32 end;

		off[i] = ad_be32(e + 4);
		len[i] = ad_be32(e + 8);
		end = off[i] + len[i];
		if (off[i] < hdr_end || end < off[i] || end > size)
			return -1;
		for (j = 0; j < i; j++)
		{
			if (end > off[j] && off[j] + len[j] > off[i])
				return -1;
		}
		if (found < 0 && ad_be32(e) == AD_ID_RESOURCE)
			found = (int) i;
	}
	if (found < 0)
		return -1;

	f->off = off[found];
	f->len = len[found];
	f->len_at = AD_HEADER_SIZE + (u32) found * AD_ENTRY_SIZE + 8;
	f->last = (u64) f->off + f->len == size;
	for (i = 0; i < n; i++)
	{
		if ((int) i != found && off[i] >= f->off)
			f->last = 0;
	}
	// the placeholder that is written when attributes exist but the resource fork does not (see ad_parse)
	if (f->len == AD_EMPTY_RSRC_SIZE && ad_pread(fd, tag, sizeof(tag), (u64) f->off + 16) == (long) sizeof(tag) &&
			!__builtin_memcmp(tag, kEmptyRsrcTag, sizeof(kEmptyRsrcTag)))
		f->len = 0;
	return 0;
}

// Opens the sidecar of `path`. The descriptor, or a negative BSD errno (-ENOATTR if there is none).
static long ad_open_side(int dfd, const char* path, int flags)
{
	char side[AD_ROOM(path)], tmp[AD_ROOM(path)], dir[AD_ROOM(path)];
	long fd;

	if (ad_pick(dfd, path, side, tmp, dir, 1) < 0)
		return -ENOATTR;
	fd = LINUX_SYSCALL(__NR_openat, dfd, side, flags, 0);
	// as in ad_load: nothing stored here
	if (fd == -LINUX_ENOENT || fd == -LINUX_ELOOP || fd == -LINUX_ENOTDIR || fd == -36 /* ENAMETOOLONG */)
		return -ENOATTR;
	return fd < 0 ? ad_err(fd) : fd;
}

static long ad_get_rsrc(int dfd, const char* path, void* value, unsigned long size, unsigned long pos)
{
	struct ad_fork f;
	unsigned long n;
	long fd = ad_open_side(dfd, path, AD_OPEN_RDONLY), r;

	if (fd < 0)
		return fd;
	if (ad_fork_find((int) fd, &f) < 0 || f.len == 0)
		r = -ENOATTR;
	else if (value == NULL)
		r = (long) f.len;
	else
	{
		// the resource fork is read from `pos` on, as far as the buffer goes (nothing past its end)
		n = pos >= f.len ? 0 : f.len - pos;
		if (n > size)
			n = size;
		r = ad_pread((int) fd, value, n, (u64) f.off + pos);
		if (r < 0)
			r = ad_err(r);
	}
	LINUX_SYSCALL(__NR_close, (int) fd);
	return r;
}

long appledouble_write_rsrc(int dfd, const char* path, const void* value, unsigned long size, unsigned long pos)
{
	char side[AD_ROOM(path)], tmp[AD_ROOM(path)], dir[AD_ROOM(path)];
	struct ad_fork f;
	u64 end = (u64) pos + size;
	u8 newlen[4];
	long dirfd, fd, r;

	if (ad_names(path, side, tmp, dir) < 0)
		return APPLEDOUBLE_REWRITE;

	// after the writers that replace the file (ad_update), which take the same lock, so the descriptor is of the
	// file that stays
	dirfd = LINUX_SYSCALL(__NR_openat, dfd, dir, LINUX_O_RDONLY | LINUX_O_CLOEXEC | LINUX_O_DIRECTORY, 0);
	if (dirfd >= 0)
		LINUX_SYSCALL(__NR_flock, (int) dirfd, LOCK_EX);

	// a "._" file beside native attributes moves to Darling's name with the rewrite
	if (ad_native_directory(dfd, dir) && ad_pick(dfd, path, side, tmp, dir, 0) == 0)
	{
		r = APPLEDOUBLE_REWRITE;
		goto out;
	}

	// whatever keeps the file from being written where it is (no sidecar, one that is not writable), the rewrite
	// either gets around or reports
	fd = ad_open_side(dfd, path, LINUX_O_RDWR | LINUX_O_CLOEXEC | LINUX_O_NOFOLLOW);
	if (fd < 0)
	{
		r = APPLEDOUBLE_REWRITE;
		goto out;
	}

	if (ad_fork_find((int) fd, &f) < 0 || f.len == 0 || !f.last)
		r = APPLEDOUBLE_REWRITE;
	// the offsets of the file are 32 bits (ad_serialize)
	else if ((u64) f.off + end > 0xffffffffull)
		r = -EINVAL;
	else
	{
		// the data first, then the length that covers it; beyond the old end the file grows, with a hole (zeroes)
		// between the old end and `pos`
		r = ad_pwrite((int) fd, value, size, (u64) f.off + pos);
		if (r == 0 && end > f.len)
		{
			ad_put32(newlen, (u32) end);
			r = ad_pwrite((int) fd, newlen, sizeof(newlen), f.len_at);
		}
		if (r < 0)
			r = ad_err(r);
	}
	LINUX_SYSCALL(__NR_close, (int) fd);

out:
	if (dirfd >= 0)
		LINUX_SYSCALL(__NR_close, (int) dirfd);
	return r;
}

long appledouble_get(int dfd, const char* path, const char* name, void* value, unsigned long size, unsigned long pos)
{
	struct ad_image im;
	struct ad_view v;
	const u8* data = NULL;
	unsigned long len = 0;
	long ret = 0;

	if (ad_is_rsrc(name))
		return ad_get_rsrc(dfd, path, value, size, pos);

	ret = ad_open(dfd, path, &im, &v);
	if (ret < 0)
		return ret;

	if (ad_is_finfo(name))
	{
		if (v.finfo != NULL)
		{
			data = v.finfo;
			len = AD_FINFO_SIZE;
		}
	}
	else if (v.canonical)
	{
		u32 cursor = v.first_entry, k;
		struct ad_attr a;

		for (k = 0; k < v.nattrs; k++)
		{
			ad_attr_at(&v, &cursor, &a);
			if (ad_name_eq(a.name, a.namelen, name))
			{
				data = a.data;
				len = a.len;
				break;
			}
		}
	}

	if (data == NULL)
		ret = -ENOATTR;
	else if (value == NULL)
		ret = (long) len;
	else if (pos != 0)
		ret = -EINVAL;
	else if (size < len)
		ret = -ERANGE;
	else
	{
		__builtin_memcpy(value, data, len);
		ret = (long) len;
	}

	ad_release(&im);
	return ret;
}

long appledouble_list(int dfd, const char* path, char* buf, unsigned long bufsize)
{
	struct ad_image im;
	struct ad_view v;
	unsigned long total = 0;
	long r = ad_open(dfd, path, &im, &v);

	if (r < 0)
		return r == -ENOATTR ? 0 : r;

#define ADD(NAME, NAMELEN) do { \
		if (buf != NULL && total + (NAMELEN) + 1 <= bufsize) \
		{ \
			__builtin_memcpy(buf + total, (NAME), (NAMELEN)); \
			buf[total + (NAMELEN)] = '\0'; \
		} \
		total += (NAMELEN) + 1; \
	} while (0)

	if (v.finfo != NULL)
		ADD(APPLEDOUBLE_FINDERINFO_NAME, sizeof(APPLEDOUBLE_FINDERINFO_NAME) - 1);
	if (v.rsrc != NULL)
		ADD(APPLEDOUBLE_RESOURCEFORK_NAME, sizeof(APPLEDOUBLE_RESOURCEFORK_NAME) - 1);
	if (v.canonical)
	{
		u32 cursor = v.first_entry, k;
		struct ad_attr a;

		for (k = 0; k < v.nattrs; k++)
		{
			ad_attr_at(&v, &cursor, &a);
			ADD((const char*) a.name, a.namelen - 1);
		}
	}
#undef ADD

	ad_release(&im);
	return (long) total;
}

// Whether `side` is a regular file that starts like an AppleDouble file, with `own` one Darling may remove
static int ad_is_sidecar(int dfd, const char* side, int own)
{
	struct linux_stat st;
	u8 head[AD_HEAD_SIZE];
	long fd, r;
	int ok = 0;

	fd = LINUX_SYSCALL(__NR_openat, dfd, side, AD_OPEN_RDONLY, 0);
	if (fd < 0)
		return 0;
	r = LINUX_SYSCALL(AD_FSTAT, (int) fd, &st);
	if (r >= 0 && S_ISREG(st.st_mode))
	{
		r = LINUX_SYSCALL(__NR_read, (int) fd, head, sizeof(head));
		ok = r >= 8 && ad_be32(head) == AD_MAGIC && ad_be32(head + 4) == AD_VERSION &&
				(!own || ad_is_own(fd, head, (unsigned long) r));
	}
	LINUX_SYSCALL(__NR_close, (int) fd);
	return ok;
}

/*
 * Writing
 */

// The file for a model. The memory is to be freed with ad_free(*out, *out_size).
static long ad_serialize(const struct ad_model* m, u8** out, unsigned long* out_size)
{
	u64 entries_len = 0, data_len = 0, total, rsrc_len, file_size, need;
	u32 data_start, i, cursor, dpos;
	u8* buf;

	for (i = 0; i < m->nattrs; i++)
	{
		entries_len += AD_ATTR_ENTRY_LEN(m->attrs[i].namelen);
		data_len += m->attrs[i].len;
	}

	// all the entries have to be within the first 64 KB, the data may go on beyond
	if (AD_ATTR_ENTRIES + entries_len > AD_MAX_ENTRIES_END)
		return -ENOSPC;
	data_start = (u32) (AD_ATTR_ENTRIES + entries_len);

	// 4096 minus the empty resource fork, and then more blocks as they are needed
	total = AD_BLOCK - AD_EMPTY_RSRC_SIZE;
	need = (u64) data_start + data_len;
	if (need > total)
		total += (need - total + AD_BLOCK - 1) / AD_BLOCK * AD_BLOCK;

	rsrc_len = m->rsrc_len ? m->rsrc_len : AD_EMPTY_RSRC_SIZE;
	file_size = total + rsrc_len;
	if (file_size > 0xffffffffull || file_size > (unsigned long) -1)
		return -EINVAL;

	buf = ad_alloc((unsigned long) file_size);
	if (buf == NULL)
		return -ENOMEM;

	ad_put32(buf, AD_MAGIC);
	ad_put32(buf + 4, AD_VERSION);
	__builtin_memcpy(buf + 8, "Mac OS X        ", 16);
	ad_put16(buf + 24, 2);
	ad_put32(buf + 26, AD_ID_FINDERINFO);
	ad_put32(buf + 30, AD_FINFO_OFFSET);
	ad_put32(buf + 34, (u32) (total - AD_FINFO_OFFSET));
	ad_put32(buf + 38, AD_ID_RESOURCE);
	ad_put32(buf + 42, (u32) total);
	ad_put32(buf + 46, (u32) rsrc_len);
	if (m->finfo != NULL)
		__builtin_memcpy(buf + AD_FINFO_OFFSET, m->finfo, AD_FINFO_SIZE);

	ad_put32(buf + AD_ATTR_HDR_OFFSET, AD_ATTR_MAGIC);
	ad_put32(buf + 92, (u32) total);
	ad_put32(buf + 96, data_start);
	ad_put32(buf + 100, (u32) data_len);
	ad_put16(buf + 118, m->nattrs);

	cursor = AD_ATTR_ENTRIES;
	dpos = data_start;
	for (i = 0; i < m->nattrs; i++)
	{
		const struct ad_attr* a = &m->attrs[i];

		ad_put32(buf + cursor, dpos);
		ad_put32(buf + cursor + 4, a->len);
		buf[cursor + 10] = (u8) a->namelen;
		__builtin_memcpy(buf + cursor + 11, a->name, a->namelen);
		cursor += AD_ATTR_ENTRY_LEN(a->namelen);
		if (a->len != 0)
			__builtin_memcpy(buf + dpos, a->data, a->len);
		dpos += a->len;
	}

	if (m->rsrc_len != 0)
		__builtin_memcpy(buf + total, m->rsrc, m->rsrc_len);
	else
	{
		// the template of an empty resource fork: a header and a map without any type
		u8* r = buf + total;

		ad_put32(r, 256);
		ad_put32(r + 4, 256);
		ad_put32(r + 12, 30);
		__builtin_memcpy(r + 16, kEmptyRsrcTag, sizeof(kEmptyRsrcTag));
		ad_put32(r + 256, 256);
		ad_put32(r + 260, 256);
		ad_put32(r + 268, 30);
		ad_put16(r + 280, 28);
		ad_put16(r + 282, 30);
		ad_put16(r + 284, 0xffff);
	}

	*out = buf;
	*out_size = (unsigned long) file_size;
	return 0;
}

// Writes `size` bytes under `tmp` and renames the file to `side`
static long ad_write_replace(int dfd, const char* path, const char* side, const char* tmp, u8* data,
		unsigned long size)
{
	struct linux_stat st;
	unsigned long done = 0;
	long fd, r;
	int tries;

	// the sidecar has the permissions of its file (without the execute bits, which mean nothing for it)
	r = LINUX_SYSCALL(AD_STATAT, dfd, path, &st, LINUX_AT_SYMLINK_NOFOLLOW);
	if (r < 0)
		return ad_err(r);

	// a sidecar that hard links share stays the same file
	{
		struct linux_stat sst;

		if (LINUX_SYSCALL(AD_STATAT, dfd, side, &sst, LINUX_AT_SYMLINK_NOFOLLOW) >= 0 && S_ISREG(sst.st_mode) &&
				sst.st_nlink > 1 && ad_is_store(dfd, side))
		{
			fd = LINUX_SYSCALL(__NR_openat, dfd, side,
					LINUX_O_WRONLY | LINUX_O_TRUNC | LINUX_O_CLOEXEC | LINUX_O_NOFOLLOW, 0);
			if (fd < 0)
				return ad_err(fd);
			__builtin_memcpy(data + AD_TAG_OFFSET, kOverflowTag, sizeof(kOverflowTag));
			while (done < size)
			{
				r = LINUX_SYSCALL(__NR_write, (int) fd, data + done, size - done);
				if (r == -LINUX_EINTR)
					continue;
				if (r <= 0)
					break;
				done += (unsigned long) r;
			}
			LINUX_SYSCALL(__NR_close, (int) fd);
			return done == size ? 0 : ad_err(r == 0 ? -LINUX_ENOSPC : r);
		}
	}

	for (tries = 0; tries < 2; tries++)
	{
		fd = LINUX_SYSCALL(__NR_openat, dfd, tmp,
				LINUX_O_WRONLY | LINUX_O_CREAT | LINUX_O_EXCL | LINUX_O_CLOEXEC | LINUX_O_NOFOLLOW, st.st_mode & 0666);
		if (fd != -LINUX_EEXIST)
			break;
		// left behind by a process that died
		LINUX_SYSCALL(__NR_unlinkat, dfd, tmp, 0);
	}
	if (fd < 0)
		return ad_err(fd);

	// beside native attributes the file says what it is
	if (ad_has_native_attributes(fd))
		__builtin_memcpy(data + AD_TAG_OFFSET, kOverflowTag, sizeof(kOverflowTag));

	while (done < size)
	{
		r = LINUX_SYSCALL(__NR_write, (int) fd, data + done, size - done);
		if (r == -LINUX_EINTR)
			continue;
		if (r <= 0)
		{
			r = r == 0 ? -LINUX_ENOSPC : r;
			LINUX_SYSCALL(__NR_close, (int) fd);
			LINUX_SYSCALL(__NR_unlinkat, dfd, tmp, 0);
			return ad_err(r);
		}
		done += (unsigned long) r;
	}
	LINUX_SYSCALL(__NR_close, (int) fd);

	r = LINUX_SYSCALL(__NR_renameat, dfd, tmp, dfd, side);
	if (r < 0)
	{
		LINUX_SYSCALL(__NR_unlinkat, dfd, tmp, 0);
		return ad_err(r);
	}
	return 0;
}

enum ad_op_kind { AD_OP_SET, AD_OP_REMOVE };

#define AD_MAX_MOVED 8

// A native attribute that moved to the sidecar to make room for the mark
struct ad_moved
{
	char name[256]; // Darwin name
	u8* value;
	unsigned long size;
};

// Takes the largest native attribute of `path` away. 0, or -1 if there is none to take.
static int ad_move_largest(const char* path, struct ad_moved* m)
{
	char lname[264];
	long n, i, len, best = -1;
	unsigned long k, bestlen = 0;

	n = LINUX_SYSCALL(__NR_llistxattr, path, NULL, 0);
	if (n <= 0 || n > 65536)
		return -1;

	char list[n];

	n = LINUX_SYSCALL(__NR_llistxattr, path, list, sizeof(list));
	if (n <= 0)
		return -1;
	for (i = 0; i < n; i += (long) ad_strlen(list + i) + 1)
	{
		const char* a = list + i;

		if (ad_strlen(a) <= 5 || ad_strlen(a) >= sizeof(lname) || __builtin_memcmp(a, "user.", 5) != 0)
			continue;
		// Darling's own, and the Finder Info, which is read from its fixed place
		if (ad_strlen(a) > 13 && !__builtin_memcmp(a, "user.darling.", 13))
			continue;
		if (ad_is_finfo(a + 5))
			continue;
		len = LINUX_SYSCALL(__NR_lgetxattr, path, a, NULL, 0);
		if (len >= 0 && (best < 0 || (unsigned long) len > bestlen))
		{
			best = i;
			bestlen = (unsigned long) len;
		}
	}
	if (best < 0)
		return -1;

	for (k = 0; k <= ad_strlen(list + best); k++)
		lname[k] = list[best + k];
	for (k = 0; lname[5 + k] != '\0' && k < sizeof(m->name) - 1; k++)
		m->name[k] = lname[5 + k];
	m->name[k] = '\0';
	m->value = ad_alloc(bestlen);
	m->size = bestlen;
	if (m->value == NULL)
		return -1;
	len = LINUX_SYSCALL(__NR_lgetxattr, path, lname, m->value, bestlen);
	if (len < 0 || LINUX_SYSCALL(__NR_lremovexattr, path, lname) < 0)
	{
		ad_free(m->value, m->size);
		return -1;
	}
	m->size = (unsigned long) len;
	return 0;
}

static void ad_move_back(const char* path, struct ad_moved* moved, int count)
{
	char lname[264];
	unsigned long k;

	while (count-- > 0)
	{
		__builtin_memcpy(lname, "user.", 5);
		for (k = 0; k <= ad_strlen(moved[count].name); k++)
			lname[5 + k] = moved[count].name[k];
		LINUX_SYSCALL(__NR_lsetxattr, path, lname, moved[count].value, moved[count].size, 0);
	}
}

// Marks `path`. The number of attributes that had to move, or a negative BSD errno.
static long ad_mark(int dfd, const char* path, struct ad_moved* moved)
{
	char buf[AD_ROOM(path)];
	const char* host = ad_host_path(dfd, path, buf);
	int count = 0;
	long r;

	for (;;)
	{
		r = LINUX_SYSCALL(__NR_lsetxattr, host, APPLEDOUBLE_MARK, "1", 1, 0);
		if (r >= 0)
			return count;
		if (r != -LINUX_ENOSPC || count == AD_MAX_MOVED || ad_move_largest(host, &moved[count]) < 0)
			break;
		count++;
	}
	ad_move_back(host, moved, count);
	while (count-- > 0)
		ad_free(moved[count].value, moved[count].size);
	return ad_err(r);
}

static void ad_unmark(int dfd, const char* path)
{
	char buf[AD_ROOM(path)];

	LINUX_SYSCALL(__NR_lremovexattr, ad_host_path(dfd, path, buf), APPLEDOUBLE_MARK);
}

// Applies one change to the sidecar of `path` (read, change, write a new file, rename it over the old).
static long ad_update(int dfd, const char* path, enum ad_op_kind kind, const char* name, const u8* data,
		unsigned long len, int options)
{
	char side[AD_ROOM(path)], tmp[AD_ROOM(path)], dir[AD_ROOM(path)];
	struct ad_image im = { NULL, 0, 0 };
	struct ad_view v;
	struct ad_model m;
	struct ad_attr* attrs = NULL;
	unsigned long attrs_size = 0;
	long dirfd, r = 0;
	int exists = 0, found = 0;
	u32 i, cursor;
	u8* out = NULL;
	unsigned long out_size = 0;
	// Darling's own sidecar, on a file system with user attributes
	char legacy[AD_ROOM(path)];
	int native, own = 0, use_legacy = 0, drop_legacy = 0, nmoved = 0, changed = 0;
	struct ad_moved moved[AD_MAX_MOVED];

	if (ad_names(path, side, tmp, dir) < 0)
		return APPLEDOUBLE_UNUSABLE;

	// writers of one directory take turns
	dirfd = ad_lock(dfd, dir, LOCK_EX, 10000);

	// renamed or removed since it was looked up
	{
		struct linux_stat st;

		if (LINUX_SYSCALL(AD_STATAT, dfd, path, &st, LINUX_AT_SYMLINK_NOFOLLOW) == -LINUX_ENOENT)
		{
			if (dirfd >= 0)
				LINUX_SYSCALL(__NR_close, (int) dirfd);
			return -ENOENT;
		}
	}

	native = ad_native_directory(dfd, dir);
	{
		struct linux_stat st;

		// a symbolic link takes no user attribute, so no mark: its sidecar is the "._" file
		if (native && LINUX_SYSCALL(AD_STATAT, dfd, path, &st, LINUX_AT_SYMLINK_NOFOLLOW) >= 0 && S_ISLNK(st.st_mode))
			native = 0;
	}
	if (native)
	{
		char store[AD_ROOM(path)], newname[AD_ROOM(path)];
		struct linux_stat st;
		unsigned long n;

		// a name too long for Darling's sidecar
		if (ad_store_name_of(path, 'a', store) < 0 || ad_store_name_of(path, 'n', newname) < 0)
		{
			r = APPLEDOUBLE_UNUSABLE;
			goto out;
		}
		own = ad_marked(dfd, path) && ad_has_filler(dfd, store);
		// someone's file of that name is not touched
		if (!own && LINUX_SYSCALL(AD_STATAT, dfd, store, &st, LINUX_AT_SYMLINK_NOFOLLOW) >= 0)
		{
			r = APPLEDOUBLE_UNUSABLE;
			goto out;
		}
		for (n = 0; n <= ad_strlen(side); n++)
			legacy[n] = side[n];
		for (n = 0; n <= ad_strlen(store); n++)
			side[n] = store[n];
		for (n = 0; n <= ad_strlen(newname); n++)
			tmp[n] = newname[n];
	}

	// without a sidecar of Darling's own yet, what a "._" file has starts it; any other file of that name is left alone
	use_legacy = native && !own && ad_is_sidecar(dfd, legacy, 0);
	r = ad_load(dfd, use_legacy ? legacy : side, &im);
	if (r == 0 && use_legacy)
		drop_legacy = !im.foreign;
	if (r == 0 && im.foreign && kind == AD_OP_REMOVE)
	{
		// what may be someone's own file does not lose anything
		r = -EPERM;
		goto out;
	}
	if (r == 0)
	{
		exists = 1;
		if (im.size == 0)
			__builtin_memset(&v, 0, sizeof(v));
		else if (ad_parse(im.data, im.size, &v) < 0 || (im.foreign && ad_has_other_entries(&v)))
		{
			r = APPLEDOUBLE_UNUSABLE;
			goto out;
		}
	}
	else if (r == -ENOENT)
	{
		r = 0;
		__builtin_memset(&v, 0, sizeof(v));
	}
	else
		goto out;

	attrs_size = sizeof(*attrs) * (v.nattrs + 1 + AD_MAX_MOVED);
	attrs = (struct ad_attr*) ad_alloc(attrs_size);
	if (attrs == NULL)
	{
		r = -ENOMEM;
		goto out;
	}

	m.finfo = v.finfo;
	m.rsrc = v.rsrc;
	m.rsrc_len = v.rsrc_len;
	m.attrs = attrs;
	m.nattrs = 0;
	cursor = v.first_entry;
	for (i = 0; i < v.nattrs; i++)
		ad_attr_at(&v, &cursor, &attrs[m.nattrs++]);

	if (native && !own)
	{
		long k;

		r = ad_mark(dfd, path, moved);
		if (r < 0)
			goto out;
		nmoved = (int) r;
		r = 0;
		for (k = 0; k < nmoved; k++)
		{
			if (ad_is_rsrc(moved[k].name))
			{
				m.rsrc = moved[k].value;
				m.rsrc_len = moved[k].size;
				continue;
			}
			attrs[m.nattrs].name = (const u8*) moved[k].name;
			attrs[m.nattrs].namelen = (u32) ad_strlen(moved[k].name) + 1;
			attrs[m.nattrs].data = moved[k].value;
			attrs[m.nattrs].len = (u32) moved[k].size;
			m.nattrs++;
		}
	}

	if (ad_is_finfo(name))
	{
		int present = v.finfo != NULL;

		if (kind == AD_OP_REMOVE)
		{
			if (!present)
				r = -ENOATTR;
			m.finfo = NULL;
		}
		else if (len != AD_FINFO_SIZE)
			r = -EINVAL;
		else if ((options & DARWIN_XATTR_CREATE) && present)
			r = -EEXIST;
		else if ((options & DARWIN_XATTR_REPLACE) && !present)
			r = -ENOATTR;
		else
			// Finder Info of all zeroes is the same as none
			m.finfo = ad_is_zero(data, len) ? NULL : data;
	}
	else if (ad_is_rsrc(name))
	{
		int present = v.rsrc != NULL;

		if (kind == AD_OP_REMOVE)
		{
			if (!present)
				r = -ENOATTR;
			m.rsrc = NULL;
			m.rsrc_len = 0;
		}
		else if (len > AD_MAX_VALUE)
			r = -EINVAL;
		else if ((options & DARWIN_XATTR_CREATE) && present)
			r = -EEXIST;
		else if ((options & DARWIN_XATTR_REPLACE) && !present)
			r = -ENOATTR;
		else
		{
			m.rsrc = data;
			m.rsrc_len = len;
		}
	}
	else
	{
		unsigned long namelen = ad_strlen(name) + 1;

		for (i = 0; i < m.nattrs; i++)
		{
			if (ad_name_eq(attrs[i].name, attrs[i].namelen, name))
			{
				found = 1;
				break;
			}
		}

		if (namelen > 255 || len > AD_MAX_VALUE)
			r = -EINVAL;
		else if (kind == AD_OP_REMOVE)
		{
			if (!found)
				r = -ENOATTR;
			else
			{
				for (; i + 1 < m.nattrs; i++)
					attrs[i] = attrs[i + 1];
				m.nattrs--;
			}
		}
		else if ((options & DARWIN_XATTR_CREATE) && found)
			r = -EEXIST;
		else if ((options & DARWIN_XATTR_REPLACE) && !found)
			r = -ENOATTR;
		else
		{
			if (!found)
			{
				i = m.nattrs++;
				attrs[i].name = (const u8*) name;
				attrs[i].namelen = (u32) namelen;
			}
			attrs[i].data = data;
			attrs[i].len = (u32) len;
		}
	}
	if (r < 0)
		goto out;

	// (not where a "._" file that is not Darling's has attributes, which would show again then)
	if (m.finfo == NULL && m.rsrc_len == 0 && m.nattrs == 0 && !(native && ad_is_sidecar(dfd, legacy, 0) && !ad_is_sidecar(dfd, legacy, 1)))
	{
		// the last attribute is gone: so is the file
		if (exists)
		{
			long u = LINUX_SYSCALL(__NR_unlinkat, dfd, use_legacy ? legacy : side, 0);
			if (u < 0 && u != -LINUX_ENOENT)
				r = ad_err(u);
		}
		if (native && r == 0)
		{
			ad_unmark(dfd, path);
			changed = 1;
		}
		goto out;
	}

	r = ad_serialize(&m, &out, &out_size);
	if (r < 0)
		goto out;
	r = ad_write_replace(dfd, path, side, tmp, out, out_size);
	if (r == 0)
	{
		changed = 1;
		if (drop_legacy)
			LINUX_SYSCALL(__NR_unlinkat, dfd, legacy, 0);
	}

out:
	if (native && !changed)
	{
		char buf[AD_ROOM(path)];

		ad_move_back(ad_host_path(dfd, path, buf), moved, nmoved);
		if (!own)
			ad_unmark(dfd, path);
	}
	while (nmoved-- > 0)
		ad_free(moved[nmoved].value, moved[nmoved].size);
	ad_free(out, out_size);
	ad_free(attrs, attrs_size);
	ad_release(&im);
	if (dirfd >= 0)
		LINUX_SYSCALL(__NR_close, (int) dirfd);
	return r;
}

long appledouble_set(int dfd, const char* path, const char* name, const void* value, unsigned long size, int options)
{
	return ad_update(dfd, path, AD_OP_SET, name, (const u8*) value, size, options);
}

long appledouble_remove(int dfd, const char* path, const char* name)
{
	// nothing to take the lock and rewrite for if the attribute is not there
	long r = appledouble_get(dfd, path, name, NULL, 0, 0);

	if (r < 0)
		return r;
	return ad_update(dfd, path, AD_OP_REMOVE, name, NULL, 0, 0);
}

/*
 * The sidecar goes with its file
 */

#define AD_LEGACY 1
#define AD_STORE 2
#define AD_OLD_STORE 4
#define AD_NEW_STORE 8
#define AD_SAME_FILE 16

int appledouble_unlink_begin(int dfd, const char* path, struct appledouble_locks* locks)
{
	char side[AD_ROOM(path)], tmp[AD_ROOM(path)], dir[AD_ROOM(path)], store[AD_ROOM(path)];
	struct linux_stat st;
	int result;

	if (ad_marked(dfd, path))
		locks->fd[0] = ad_lock_directory_of(dfd, path);
	result = ad_store_of(dfd, path, store) ? AD_STORE : 0;

	if (ad_names(path, side, tmp, dir) < 0 || !ad_is_sidecar(dfd, side, 1))
		return result;
	// a file that has another hard link is still there
	if (LINUX_SYSCALL(AD_STATAT, dfd, path, &st, LINUX_AT_SYMLINK_NOFOLLOW) >= 0 && !S_ISDIR(st.st_mode) &&
			st.st_nlink > 1)
		return result;
	return result | AD_LEGACY;
}

void appledouble_unlink_end(int dfd, const char* path, int sidecars)
{
	char side[AD_ROOM(path)], tmp[AD_ROOM(path)], dir[AD_ROOM(path)];

	if ((sidecars & AD_STORE) && ad_store_name_of(path, 'a', side) == 0)
		LINUX_SYSCALL(__NR_unlinkat, dfd, side, 0);
	if ((sidecars & AD_LEGACY) && ad_names(path, side, tmp, dir) == 0)
		LINUX_SYSCALL(__NR_unlinkat, dfd, side, 0);
}

int appledouble_rename_begin(int olddfd, const char* oldpath, int newdfd, const char* newpath,
		struct appledouble_locks* locks)
{
	char store[(AD_ROOM(oldpath) > AD_ROOM(newpath)) ? AD_ROOM(oldpath) : AD_ROOM(newpath)];
	struct linux_stat a, b;
	int result = 0;

	// renaming a name to another name of the same file does nothing
	if (LINUX_SYSCALL(AD_STATAT, olddfd, oldpath, &a, LINUX_AT_SYMLINK_NOFOLLOW) >= 0 &&
			LINUX_SYSCALL(AD_STATAT, newdfd, newpath, &b, LINUX_AT_SYMLINK_NOFOLLOW) >= 0 &&
			a.st_ino == b.st_ino && a.st_dev == b.st_dev)
		return AD_SAME_FILE;
	if (ad_marked(olddfd, oldpath) || ad_marked(newdfd, newpath))
		ad_lock_both(olddfd, oldpath, newdfd, newpath, locks);
	if (ad_store_of(olddfd, oldpath, store))
		result |= AD_OLD_STORE;
	if (ad_store_of(newdfd, newpath, store))
		result |= AD_NEW_STORE;
	return result;
}

void appledouble_rename_end(int olddfd, const char* oldpath, int newdfd, const char* newpath, int sidecars,
		int exchange, const struct appledouble_locks* locks)
{
	APPLEDOUBLE_LOCKS(late);
	char oside[AD_ROOM(oldpath)], otmp[AD_ROOM(oldpath)], odir[AD_ROOM(oldpath)];
	char nside[AD_ROOM(newpath)], ntmp[AD_ROOM(newpath)], ndir[AD_ROOM(newpath)];
	char ostore[AD_ROOM(oldpath)], nstore[AD_ROOM(newpath)], spare[AD_ROOM(oldpath)];
	struct linux_stat st;
	int have_old = (sidecars & AD_OLD_STORE) && ad_store_name_of(oldpath, 'a', ostore) == 0;
	int have_new = (sidecars & AD_NEW_STORE) && ad_store_name_of(newpath, 'a', nstore) == 0;

	if (sidecars & AD_SAME_FILE)
		return;

	// The first large attribute may have been written while the file was being renamed: its mark came along, its
	// sidecar is at the old name, or about to be.
	if (!exchange && !have_old && locks->fd[0] < 0 && ad_marked(newdfd, newpath) &&
			ad_store_name_of(oldpath, 'a', ostore) == 0)
	{
		late.fd[0] = ad_lock_directory_of(olddfd, oldpath);
		have_old = ad_has_filler(olddfd, ostore) &&
				LINUX_SYSCALL(AD_STATAT, olddfd, oldpath, &st, LINUX_AT_SYMLINK_NOFOLLOW) == -LINUX_ENOENT;
	}

	if (exchange)
	{
		// both files stay; their sidecars change places
		if (have_old && have_new && ad_store_name_of(oldpath, 'n', spare) == 0)
		{
			if (LINUX_SYSCALL(__NR_renameat, olddfd, ostore, olddfd, spare) >= 0)
			{
				LINUX_SYSCALL(__NR_renameat, newdfd, nstore, olddfd, ostore);
				LINUX_SYSCALL(__NR_renameat, olddfd, spare, newdfd, nstore);
			}
		}
		else if (have_old && ad_store_name_of(newpath, 'a', nstore) == 0 &&
				LINUX_SYSCALL(AD_STATAT, newdfd, nstore, &st, LINUX_AT_SYMLINK_NOFOLLOW) < 0)
			LINUX_SYSCALL(__NR_renameat, olddfd, ostore, newdfd, nstore);
		else if (have_new && ad_store_name_of(oldpath, 'a', ostore) == 0 &&
				LINUX_SYSCALL(AD_STATAT, olddfd, ostore, &st, LINUX_AT_SYMLINK_NOFOLLOW) < 0)
			LINUX_SYSCALL(__NR_renameat, newdfd, nstore, olddfd, ostore);
		return;
	}

	if (have_old)
	{
		// not over someone's file of that name
		if (ad_store_name_of(newpath, 'a', nstore) == 0 &&
				(have_new || LINUX_SYSCALL(AD_STATAT, newdfd, nstore, &st, LINUX_AT_SYMLINK_NOFOLLOW) < 0))
			LINUX_SYSCALL(__NR_renameat, olddfd, ostore, newdfd, nstore);
	}
	else if (have_new)
		// whatever the file that was replaced had is not of its replacement
		LINUX_SYSCALL(__NR_unlinkat, newdfd, nstore, 0);

	// the "._" files
	if (ad_names(oldpath, oside, otmp, odir) < 0 || ad_names(newpath, nside, ntmp, ndir) < 0)
		return;

	if (ad_is_sidecar(olddfd, oside, 0))
	{
		// not over a "._" file that may be someone's own
		if (LINUX_SYSCALL(AD_STATAT, newdfd, nside, &st, LINUX_AT_SYMLINK_NOFOLLOW) < 0 ||
				ad_is_sidecar(newdfd, nside, 1))
			LINUX_SYSCALL(__NR_renameat, olddfd, oside, newdfd, nside);
	}
	else if (ad_is_sidecar(newdfd, nside, 1))
		// whatever the file that was replaced had is not of its replacement
		LINUX_SYSCALL(__NR_unlinkat, newdfd, nside, 0);
}

void appledouble_linked(int olddfd, const char* oldpath, int newdfd, const char* newpath)
{
	char ostore[AD_ROOM(oldpath)], nstore[AD_ROOM(newpath)];

	APPLEDOUBLE_LOCKS(locks);

	// the mark is on the file, so the new name has it; it gets a name of the sidecar too
	if (ad_marked(olddfd, oldpath))
		locks.fd[0] = ad_lock_directory_of(olddfd, oldpath);
	if (ad_store_of(olddfd, oldpath, ostore) && ad_store_name_of(newpath, 'a', nstore) == 0)
		LINUX_SYSCALL(__NR_linkat, olddfd, ostore, newdfd, nstore, 0);
}

// One pass over the directory: whether it holds only sidecars of files that are gone; removes them with `remove`
static int ad_orphans(int dirfd, int remove)
{
	char buf[2048], companion[256];
	long n, pos;
	int found = 0;

	if (LINUX_SYSCALL(__NR_lseek, dirfd, 0, 0 /* SEEK_SET */) < 0)
		return 0;
	while ((n = LINUX_SYSCALL(__NR_getdents64, dirfd, buf, sizeof(buf))) > 0)
	{
		for (pos = 0; pos < n;)
		{
			// struct linux_dirent64: d_ino, d_off, d_reclen, d_type, d_name
			const char* name = buf + pos + 19;
			unsigned short reclen;
			struct linux_stat st;
			unsigned long k;

			__builtin_memcpy(&reclen, buf + pos + 16, sizeof(reclen));
			pos += reclen;
			if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0')))
				continue;
			if (!appledouble_store_name(name) || !ad_has_filler(dirfd, name))
				return 0;
			for (k = 0; name[AD_PREFIX_LEN + k] != '\0' && k < sizeof(companion) - 1; k++)
				companion[k] = name[AD_PREFIX_LEN + k];
			companion[k] = '\0';
			if (LINUX_SYSCALL(AD_STATAT, dirfd, companion, &st, LINUX_AT_SYMLINK_NOFOLLOW) >= 0)
				return 0;
			found = 1;
			if (remove)
				LINUX_SYSCALL(__NR_unlinkat, dirfd, name, 0);
		}
	}
	return n == 0 && found;
}

int appledouble_remove_orphans(int dfd, const char* path)
{
	long fd = LINUX_SYSCALL(__NR_openat, dfd, path,
			LINUX_O_RDONLY | LINUX_O_DIRECTORY | LINUX_O_NOFOLLOW | LINUX_O_CLOEXEC, 0);
	int r = 0;

	if (fd < 0)
		return 0;
	if (ad_orphans((int) fd, 0))
	{
		ad_orphans((int) fd, 1);
		r = 1;
	}
	LINUX_SYSCALL(__NR_close, (int) fd);
	return r;
}
