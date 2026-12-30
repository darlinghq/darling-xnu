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
 * A rename of its file takes it along. An attribute that does not fit the host is added to it, which makes it
 * Darling's own. On a file system without user attributes every AppleDouble file is the sidecar.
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

#define AD_ATTR_ENTRY_LEN(namelen) ((11u + (namelen) + 3u) & ~3u)

#define LOCK_EX 2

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
	char side[AD_PATH_MAX], tmp[AD_PATH_MAX], dir[AD_PATH_MAX];
	long r;

	if (ad_names(path, side, tmp, dir) < 0)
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
	char side[AD_PATH_MAX], tmp[AD_PATH_MAX], dir[AD_PATH_MAX];
	long fd;

	if (ad_names(path, side, tmp, dir) < 0)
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
	char side[AD_PATH_MAX], tmp[AD_PATH_MAX], dir[AD_PATH_MAX];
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

// Applies one change to the sidecar of `path` (read, change, write a new file, rename it over the old).
static long ad_update(int dfd, const char* path, enum ad_op_kind kind, const char* name, const u8* data,
		unsigned long len, int options)
{
	char side[AD_PATH_MAX], tmp[AD_PATH_MAX], dir[AD_PATH_MAX];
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

	if (ad_names(path, side, tmp, dir) < 0)
		return APPLEDOUBLE_UNUSABLE;

	// writers of one directory take turns; readers do not need the lock
	dirfd = LINUX_SYSCALL(__NR_openat, dfd, dir, LINUX_O_RDONLY | LINUX_O_CLOEXEC | LINUX_O_DIRECTORY, 0);
	if (dirfd >= 0)
		LINUX_SYSCALL(__NR_flock, (int) dirfd, LOCK_EX);

	r = ad_load(dfd, side, &im);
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

	attrs_size = sizeof(*attrs) * (v.nattrs + 1);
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

	if (m.finfo == NULL && m.rsrc_len == 0 && m.nattrs == 0)
	{
		// the last attribute is gone: so is the file
		if (exists)
		{
			long u = LINUX_SYSCALL(__NR_unlinkat, dfd, side, 0);
			if (u < 0 && u != -LINUX_ENOENT)
				r = ad_err(u);
		}
		goto out;
	}

	r = ad_serialize(&m, &out, &out_size);
	if (r < 0)
		goto out;
	r = ad_write_replace(dfd, path, side, tmp, out, out_size);

out:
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

int appledouble_unlink_begin(int dfd, const char* path)
{
	char side[AD_PATH_MAX], tmp[AD_PATH_MAX], dir[AD_PATH_MAX];
	struct linux_stat st;

	if (ad_names(path, side, tmp, dir) < 0 || !ad_is_sidecar(dfd, side, 1))
		return 0;
	// a file that has another hard link is still there
	if (LINUX_SYSCALL(AD_STATAT, dfd, path, &st, LINUX_AT_SYMLINK_NOFOLLOW) >= 0 && !S_ISDIR(st.st_mode) &&
			st.st_nlink > 1)
		return 0;
	return 1;
}

void appledouble_unlink_end(int dfd, const char* path)
{
	char side[AD_PATH_MAX], tmp[AD_PATH_MAX], dir[AD_PATH_MAX];

	if (ad_names(path, side, tmp, dir) < 0)
		return;
	LINUX_SYSCALL(__NR_unlinkat, dfd, side, 0);
}

void appledouble_rename(int olddfd, const char* oldpath, int newdfd, const char* newpath)
{
	char oside[AD_PATH_MAX], otmp[AD_PATH_MAX], odir[AD_PATH_MAX];
	char nside[AD_PATH_MAX], ntmp[AD_PATH_MAX], ndir[AD_PATH_MAX];

	if (ad_names(oldpath, oside, otmp, odir) < 0 || ad_names(newpath, nside, ntmp, ndir) < 0)
		return;

	if (ad_is_sidecar(olddfd, oside, 0))
	{
		struct linux_stat st;

		// not over a "._" file that may be someone's own
		if (LINUX_SYSCALL(AD_STATAT, newdfd, nside, &st, LINUX_AT_SYMLINK_NOFOLLOW) < 0 ||
				ad_is_sidecar(newdfd, nside, 1))
			LINUX_SYSCALL(__NR_renameat, olddfd, oside, newdfd, nside);
	}
	else if (ad_is_sidecar(newdfd, nside, 1))
		// whatever the file that was replaced had is not of its replacement
		LINUX_SYSCALL(__NR_unlinkat, newdfd, nside, 0);
}
