/*
 * This file is part of Darling.
 *
 * Copyright (C) 2026 Lubos Dolezel
 *
 * Darling is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Darling is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Darling.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <darling/emulation/xnu_syscall/bsd/impl/unistd/access_extended.h>

#include <stdint.h>
#include <sys/errno.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/xnu_syscall/bsd/helper/stat/linux_statfs.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/faccessat.h>

extern char* strcpy(char* dst, const char* src);

// The table that accessx_np() hands over (<sys/unistd.h>): an array of
// descriptors followed by the NUL-terminated paths they point at.
struct accessx_entry {
	unsigned int name_offset;
	int flags;
	int pad[2];
};

#define MAX_DESCRIPTORS 100
#define MAX_TABLE_SIZE (16 * 1024)
#define MAX_PATH 1024

#define POSIX_X_OK 1
#define POSIX_W_OK 2
#define POSIX_R_OK 4

#define READ_OK    (1 << 9)
#define WRITE_OK   (1 << 10)
#define EXECUTE_OK (1 << 11)
#define DELETE_OK  (1 << 12)
#define APPEND_OK  (1 << 13)
#define RMFILE_OK  (1 << 14)
#define RATTR_OK   (1 << 15)
#define WATTR_OK   (1 << 16)
#define REXT_OK    (1 << 17)
#define WEXT_OK    (1 << 18)
#define RPERM_OK   (1 << 19)
#define WPERM_OK   (1 << 20)
#define CHOWN_OK   (1 << 21)

// Rights to change the attributes and permissions of a file.
#define ATTRIBUTE_OK (WATTR_OK | WPERM_OK)

// The extended rights reduced to the POSIX ones the host checks. Reading
// attributes, extended attributes or permissions needs only the lookup;
// changing them is allowed where writing is (Darling enforces no ACLs).
static int posix_mode(int flags)
{
	int mode = flags & (POSIX_R_OK | POSIX_W_OK | POSIX_X_OK);

	if (flags & (READ_OK | REXT_OK))
		mode |= POSIX_R_OK;
	if (flags & (WRITE_OK | APPEND_OK | RMFILE_OK | WATTR_OK | WEXT_OK | WPERM_OK | CHOWN_OK))
		mode |= POSIX_W_OK;
	if (flags & EXECUTE_OK)
		mode |= POSIX_X_OK;
	return mode;
}

// Deleting an entry takes write and search rights in its directory.
static long check_delete(int fd, const char* path)
{
	char parent[MAX_PATH];
	size_t length = 0, slash = (size_t) -1;

	while (path[length] != '\0') {
		if (length + 1 >= sizeof(parent))
			return -ENAMETOOLONG;
		parent[length] = path[length];
		length++;
	}
	// ignore trailing slashes, then find the one before the last component
	while (length > 1 && parent[length - 1] == '/')
		length--;
	for (size_t i = 0; i < length; i++) {
		if (parent[i] == '/')
			slash = i;
	}

	if (slash == (size_t) -1) {
		parent[0] = '.';
		parent[1] = '\0';
	} else {
		parent[slash == 0 ? 1 : slash] = '\0';
	}
	return sys_faccessat(fd, parent, POSIX_W_OK | POSIX_X_OK, 0);
}

// Whether the caller owns the file and its file system can be written.
static int owns_writable_file(int fd, const char* filename, int flag)
{
	struct vchroot_expand_args vc;
	struct linux_stat st;
	struct linux_statfs64 fs;
#ifdef __NR_getuid32
	const int nr_getuid = __NR_getuid32; // the plain i386 one has 16-bit ids
	const int nr_geteuid = __NR_geteuid32;
#else
	const int nr_getuid = __NR_getuid;
	const int nr_geteuid = __NR_geteuid;
#endif

	vc.flags = (flag & (BSD_AT_SYMLINK_NOFOLLOW | BSD_AT_SYMLINK_NOFOLLOW_ANY)) ? 0 : VCHROOT_FOLLOW;
	vc.flags |= atflags_bsd_to_vchroot(flag);
	vc.dfd = atfd(fd);
	strcpy(vc.path, filename);
	if (vchroot_expand(&vc) < 0)
		return 0;
	vchroot_rebase_beneath(&vc);

	const int stat_flags = (flag & (BSD_AT_SYMLINK_NOFOLLOW | BSD_AT_SYMLINK_NOFOLLOW_ANY))
		? LINUX_AT_SYMLINK_NOFOLLOW : 0;
#ifdef __NR_newfstatat
	if (LINUX_SYSCALL(__NR_newfstatat, vc.dfd, vc.path, &st, stat_flags) < 0)
#else
	if (LINUX_SYSCALL(__NR_fstatat64, vc.dfd, vc.path, &st, stat_flags) < 0)
#endif
		return 0;
	if ((uint32_t) st.st_uid != (uint32_t) LINUX_SYSCALL((flag & BSD_AT_EACCESS) ? nr_geteuid : nr_getuid))
		return 0;

	// Linux reports the mode before a read-only mount
	char path[4096];
	const char* host = vc.path;
	if (vc.path[0] != '/' && vc.dfd != -100)
	{
		__simple_snprintf(path, sizeof(path), "/proc/self/fd/%d/%s", vc.dfd, vc.path);
		host = path;
	}
	return linux_statfs_path(host, &fs) >= 0 && !(fs.f_flags & 1 /* ST_RDONLY */);
}

// The owner of a file may change its attributes and permissions whatever its mode is, as with chmod() and
// chflags(); black-box observation on macOS 10.14.4 and 26.7.3. Anyone else needs write access.
// Test: darling/tests/access-extended-rights.c
static long check_rights(int fd, const char* filename, int rights, int flag)
{
	long error = sys_faccessat(fd, filename, posix_mode(rights & ~ATTRIBUTE_OK), flag);

	if (error == 0 && (rights & ATTRIBUTE_OK))
	{
		error = sys_faccessat(fd, filename, POSIX_W_OK, flag);
		if (error == -EACCES && owns_writable_file(fd, filename, flag))
			error = 0;
	}
	if (error == 0 && (rights & DELETE_OK))
		error = check_delete(fd, filename);
	return error;
}

// access() and faccessat() with extended rights (_READ_OK and the others of <sys/unistd.h>). The POSIX bits beside
// them are ignored, as in XNU: black-box observation on macOS 26.7.3.
long sys_faccessat_rights(int fd, const char* filename, int rights, int flag)
{
	return check_rights(fd, filename, rights & ~(POSIX_R_OK | POSIX_W_OK | POSIX_X_OK), flag);
}

// Errors that belong to one entry; anything else fails the whole call.
static int entry_error(long error)
{
	switch (error) {
		case -EFAULT:
		case -ENAMETOOLONG:
		case -ELOOP:
		case -EINVAL:
		case -EBADF:
		case -ENOMEM:
			return 0;
		default:
			return 1;
	}
}

// access_extended() checks several rights on several paths at once against
// the real user and group, one result (0 or an errno) per descriptor. A
// descriptor whose name offset is 0 refers to the previous descriptor's path.
// Like XNU, the uid argument is not used.
//
// QUIRK: the table's last byte counts as a NUL whatever it is, instead of the
// call failing with EINVAL. Not documented; callers pass a size that includes
// a byte they never set. Evidence: black-box observation on macOS 26.7.3
// (tier 2), and the published XNU source of access_extended().
// Test: darling/tests/accessx-last-byte.c
long sys_access_extended(const void* entries, size_t size, int* results, unsigned int uid)
{
	const struct accessx_entry* table = (const struct accessx_entry*) entries;
	const char* bytes = (const char*) entries;
	size_t max_count, count;
	const char* path = NULL;
	char last[MAX_PATH];

	if (size > MAX_TABLE_SIZE)
		return -ENOMEM;
	if (size < sizeof(struct accessx_entry) + 2)
		return -EINVAL;
	if (entries == NULL || results == NULL)
		return -EFAULT;

	// The descriptors end where the first path starts.
	max_count = (size - 2) / sizeof(struct accessx_entry);
	count = max_count;
	for (size_t i = 0; i < count; i++) {
		size_t index = table[i].name_offset / sizeof(struct accessx_entry);

		if (table[i].name_offset >= size || index > max_count || (index != 0 && index <= i))
			return -EINVAL;
		if (index == 0) {
			if (i == 0)
				return -EINVAL;
			continue;
		}
		if (index < count)
			count = index;
	}
	if (count > MAX_DESCRIPTORS)
		return -ENOMEM;

	for (size_t i = 0; i < count; i++) {
		long error;

		if (table[i].name_offset != 0) {
			size_t left = size - 1 - table[i].name_offset, length = 0;

			path = bytes + table[i].name_offset;
			while (length < left && path[length] != '\0')
				length++;
			if (length == left && path[length] != '\0') {
				// The table ends this path; it is the caller's and is not written to.
				if (length >= sizeof(last)) {
					path = NULL;
				} else {
					for (size_t j = 0; j < length; j++)
						last[j] = path[j];
					last[length] = '\0';
					path = last;
				}
			}
		}
		if (path == NULL)
			return -ENAMETOOLONG;

		error = check_rights(BSD_AT_FDCWD, path, table[i].flags, 0);
		if (error < 0 && !entry_error(error))
			return error;
		results[i] = (int) -error;
	}
	return 0;
}
