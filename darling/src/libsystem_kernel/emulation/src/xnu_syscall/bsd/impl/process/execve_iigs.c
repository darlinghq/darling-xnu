/*
 * Copyright (C) 2026 Lubos Dolezel
 *
 * See execve_iigs.h. The load file is that of the GS/OS Reference, appendix F, the types in the Finder information are those of its
 * table 15-2, and the AppleDouble file is that of RFC 1740.
 */
#include <darling/emulation/xnu_syscall/bsd/impl/process/execve_iigs.h>

#include <stddef.h>
#include <stdint.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/xattr_store.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/lseek.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/pread.h>

#define TYPE_S16 0xB3
#define NO_TYPE (-1)
#define PRODOS_ENTRY 11
#define PRODOS_ENTRY_SIZE 8
#define MAX_ENTRIES 256
#define LSEEK_END 2
#define FOURCC(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

static uint32_t be32(const uint8_t* p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static int hex_digit(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	c |= 0x20;
	return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

int execve_iigs_candidate(const uint8_t* head, long head_len, long long size)
{
	long long length;

	if (head_len < 44 || size < 55)
		return 0;
	// the header of the first segment: its numbers have four bytes, the lowest first, and it is segment 1
	if (head[14] != 4 || head[32] != 0 || head[34] != 1 || head[35] != 0)
		return 0;
	length = (long long) (((uint32_t) head[3] << 24) | ((uint32_t) head[2] << 16) | ((uint32_t) head[1] << 8) | head[0]);
	if (head[15] == 2)
		return length >= 55 && length <= size;
	// version 1 counts blocks of 512 bytes, and the last one can be cut off
	return head[15] == 1 && length > 0 && (length - 1) * 512 < size;
}

// The type in the ProDOS entry of an AppleDouble file, or NO_TYPE
static int prodos_type(int fd)
{
	uint8_t header[26], entry[12], info[PRODOS_ENTRY_SIZE];
	long long size = sys_lseek(fd, 0, LSEEK_END);
	uint32_t count, found = 0;

	if (sys_pread_nocancel(fd, header, sizeof header, 0) != sizeof header || be32(header) != 0x00051607 || be32(header + 4) != 0x00020000)
		return NO_TYPE;
	count = (uint32_t) header[24] << 8 | header[25];
	if (count > MAX_ENTRIES)
		return NO_TYPE;
	for (uint32_t i = 0; i < count; i++)
	{
		if (sys_pread_nocancel(fd, entry, sizeof entry, (long long) (sizeof header + i * sizeof entry)) != sizeof entry)
			return NO_TYPE;

		uint32_t at = be32(entry + 4), length = be32(entry + 8);

		// A file with an entry outside of it, or two ProDOS entries, is damaged.
		if (at > size || length > size - at || (length != 0 && at < sizeof header + count * sizeof entry))
			return NO_TYPE;
		if (be32(entry) != PRODOS_ENTRY)
			continue;
		if (found != 0 || length != PRODOS_ENTRY_SIZE)
			return NO_TYPE;
		found = at;
	}
	if (found == 0 || sys_pread_nocancel(fd, info, sizeof info, (long long) found) != sizeof info)
		return NO_TYPE;
	return info[2] << 8 | info[3];
}

static int companion_type(int dfd, const char* path, size_t name_at)
{
	char companion[4096 + 3];
	size_t i;
	int fd, type;

	for (i = 0; i < name_at; i++)
		companion[i] = path[i];
	companion[i++] = '.';
	companion[i++] = '_';
	for (; path[i - 2] != '\0'; i++)
		companion[i] = path[i - 2];
	companion[i] = '\0';
	fd = LINUX_SYSCALL(__NR_openat, dfd, companion, LINUX_O_RDONLY | LINUX_O_CLOEXEC | LINUX_O_NOFOLLOW | LINUX_O_NONBLOCK | LINUX_O_LARGEFILE, 0);
	if (fd < 0)
		return NO_TYPE;
	type = prodos_type(fd);
	close_internal(fd);
	return type;
}

static int name_type(const char* name, size_t length)
{
	int value = 0;

	if (length <= 7 || name[length - 7] != ',')
		return NO_TYPE;
	for (size_t i = length - 6; i < length; i++)
	{
		int digit = hex_digit(name[i]);

		if (digit < 0)
			return NO_TYPE;
		if (i < length - 4)
			value = value << 4 | digit;
	}
	return value;
}

static int finder_type(const struct xattr_target* t)
{
	uint8_t info[32];

	if (xattr_store_get(t, "com.apple.FinderInfo", info, sizeof info, 0, 0) < 8 || be32(info + 4) != FOURCC('p', 'd', 'o', 's'))
		return NO_TYPE;
	if (be32(info) == FOURCC('P', 'S', '1', '6'))
		return TYPE_S16;
	// 'p' with the type and the auxiliary type, or the type in two digits and two spaces
	if (info[0] == 'p')
		return info[1];
	if (info[2] == ' ' && info[3] == ' ' && hex_digit((char) info[0]) >= 0 && hex_digit((char) info[1]) >= 0)
		return hex_digit((char) info[0]) << 4 | hex_digit((char) info[1]);
	return NO_TYPE;
}

int execve_iigs_app(int dfd, const char* path)
{
	struct xattr_target t = { .fd = -1, .dfd = dfd, .path = path, .nofollow = 0 };
	size_t name_at = 0, length = 0;
	int type;

	for (; path[length] != '\0'; length++)
		if (path[length] == '/')
			name_at = length + 1;
	// a companion is no application itself
	if (length > 4095 || (path[name_at] == '.' && path[name_at + 1] == '_'))
		return 0;
	type = companion_type(dfd, path, name_at);
	if (type == NO_TYPE)
		type = name_type(path + name_at, length - name_at);
	if (type == NO_TYPE)
		type = finder_type(&t);
	return type == TYPE_S16;
}
