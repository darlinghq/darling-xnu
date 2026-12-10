/*
 * Copyright (C) 2026 Lubos Dolezel
 *
 * See execve_classic.h. The resource map is read with the layout of Inside Macintosh: More Macintosh
 * Toolbox, "Resource File Format": a 16-byte header (offsets and lengths of the data and the map), and in the map
 * a type list (a count minus one, then 8 bytes per type: type, count minus one, offset of its reference list from the
 * start of the type list) and reference lists of 12 bytes each (the ID first).
 */
#include <darling/emulation/xnu_syscall/bsd/impl/process/execve_classic.h>

#include <stddef.h>
#include <stdint.h>

#include <pef/macbinary.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/xattr_store.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/lseek.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/pread.h>

#define RSRC_NAME "com.apple.ResourceFork"
#define FINDERINFO_NAME "com.apple.FinderInfo"
#define LSEEK_END 2

#define FOURCC(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))
#define TYPE_CFRG FOURCC('c', 'f', 'r', 'g')
#define TYPE_CODE FOURCC('C', 'O', 'D', 'E')

// a resource fork, wherever it is kept: the attribute of the file, or a range of a file
struct rsrc_fork
{
	const struct xattr_target* attr; // the attribute of this file, or NULL
	int fd;                          // else the file, from `base` for `length` bytes
	unsigned long long base;
	unsigned long long length;
};

static uint32_t be32(const uint8_t* p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t be16(const uint8_t* p)
{
	return ((uint32_t)p[0] << 8) | p[1];
}

static int fork_read(const struct rsrc_fork* f, unsigned long long off, void* buf, unsigned len)
{
	if (off > f->length || len > f->length - off)
		return 0;
	if (f->attr != NULL)
		return xattr_store_get(f->attr, RSRC_NAME, buf, len, (unsigned int) off, 0) == (long) len;
	return sys_pread_nocancel(f->fd, buf, (int) len, (long long) (f->base + off)) == (long) len;
}

static int is_pef(const uint8_t* p)
{
	return p[0] == 'J' && p[1] == 'o' && p[2] == 'y' && p[3] == '!' && p[4] == 'p' && p[5] == 'e' && p[6] == 'f' && p[7] == 'f';
}

// Whether the resource file has a cfrg or CODE resource with ID 0: what a PEF (cfrg) or a 68k (CODE) application has.
static int fork_has_code(const struct rsrc_fork* f)
{
	uint8_t h[16], m[28], c[2], t[8], refs[12 * 16];
	uint32_t map_off, map_len, tl, types, i;

	if (!fork_read(f, 0, h, sizeof h))
		return 0;
	map_off = be32(h + 4);
	map_len = be32(h + 12);
	if (map_len < 30 || map_off < 16 || map_off > f->length || map_len > f->length - map_off)
		return 0;
	if (!fork_read(f, map_off, m, sizeof m))
		return 0;
	tl = be16(m + 24);
	if (tl < sizeof m || tl > map_len - 2)
		return 0;
	if (!fork_read(f, map_off + tl, c, 2))
		return 0;
	types = (be16(c) + 1) & 0xFFFF; // the count is stored minus one; 0xFFFF is no type at all
	for (i = 0; i < types; i++)
	{
		uint32_t type, n, at, j, k;

		if (2 + 8 * (i + 1) > map_len - tl)
			return 0;
		if (!fork_read(f, map_off + tl + 2 + 8 * i, t, sizeof t))
			return 0;
		type = be32(t);
		if (type != TYPE_CFRG && type != TYPE_CODE)
			continue;
		n = be16(t + 4) + 1;
		at = be16(t + 6);
		if (at > map_len - tl)
			return 0;
		for (j = 0; j < n; j += k)
		{
			k = n - j < 16 ? n - j : 16;
			if (12 * (j + k) > map_len - tl - at)
				return 0;
			if (!fork_read(f, (unsigned long long) map_off + tl + at + 12 * j, refs, 12 * k))
				return 0;
			for (uint32_t r = 0; r < k; r++)
				if (be16(refs + 12 * r) == 0)
					return 1;
		}
	}
	return 0;
}

// the data fork of a MacBinary file of type APPL is a PEF container, or its resource fork has cfrg 0 or CODE 0
static int macbinary_app(int fd, const uint8_t* head, long head_len, unsigned long long file_size)
{
	const uint8_t* data = head;
	const uint8_t* fork;
	size_t data_len = (size_t) file_size, fork_len;
	uint8_t magic[8];
	struct rsrc_fork f;

	// Only the 128-byte header (and its secondary header, if any) is looked at by these helpers: they are given the length
	// of the whole file, and their results are offsets from `head`, not pointers that are read past it.
	if (head_len < 128 || !macbinary_unwrap(&data, &data_len) || data == head)
		return 0;
	if (head[65] != 'A' || head[66] != 'P' || head[67] != 'P' || head[68] != 'L')
		return 0;
	if (data_len >= 8 && sys_pread_nocancel(fd, magic, 8, (long long) (data - head)) == 8 && is_pef(magic))
		return 1;
	if (macbinary_resource_fork(head, (size_t) file_size, &fork, &fork_len) != 1)
		return 0;
	f.attr = NULL;
	f.fd = fd;
	f.base = (unsigned long long) (fork - head);
	f.length = fork_len;
	return fork_has_code(&f);
}

// the Finder info, when the file has one, says the file is not an application
static int finder_type_not_appl(const struct xattr_target* t)
{
	uint8_t info[32];

	if (xattr_store_get(t, FINDERINFO_NAME, info, sizeof info, 0, 0) < 4)
		return 0;
	return !(info[0] == 'A' && info[1] == 'P' && info[2] == 'P' && info[3] == 'L');
}

static int rsrc_sidecar_app(const char* guest_path)
{
	char name[4096 + 8];
	struct rsrc_fork f;
	long long size;
	int fd, i = 0, ret;

	while (guest_path[i] && i < 4096)
	{
		name[i] = guest_path[i];
		i++;
	}
	if (guest_path[i])
		return 0;
	name[i++] = '.'; name[i++] = 'r'; name[i++] = 's'; name[i++] = 'r'; name[i++] = 'c'; name[i] = 0;
	fd = sys_open_nocancel(name, BSD_O_RDONLY, 0);
	if (fd < 0)
		return 0;
	size = sys_lseek(fd, 0, LSEEK_END);
	f.attr = NULL;
	f.fd = fd;
	f.base = 0;
	f.length = size > 0 ? (unsigned long long) size : 0;
	ret = fork_has_code(&f);
	close_internal(fd);
	return ret;
}

int execve_classic_candidate(const uint8_t* head, long head_len)
{
	long i;

	if (head_len >= 8 && is_pef(head))
		return 1;
	if (head_len < 4)
		return 1;
	if (head[0] == '#' && head[1] == '!')
		return 0;
	// the first bytes are text: the caller runs it as a script
	for (i = 0; i < 4; i++)
		if (head[i] < 0x20 || head[i] >= 0x7F)
			break;
	return i < 4;
}

int execve_classic_app(int fd, int dfd, const char* path, const char* guest_path, const uint8_t* head, long head_len)
{
	struct xattr_target t;
	struct rsrc_fork f;
	long long size;

	if (head_len >= 8 && is_pef(head))
		return 1;
	size = sys_lseek(fd, 0, LSEEK_END);
	if (size < 0 || size > 0x7FFFFFFF)
		return 0;
	if (macbinary_app(fd, head, head_len, (unsigned long long) size))
		return 1;
	t.fd = -1;
	t.dfd = dfd;
	t.path = path;
	t.nofollow = 0;
	f.attr = &t;
	f.fd = -1;
	f.base = 0;
	f.length = xattr_store_rsrc_length(&t);
	if (f.length > 0)
		return fork_has_code(&f) && !finder_type_not_appl(&t);
	return rsrc_sidecar_app(guest_path);
}
