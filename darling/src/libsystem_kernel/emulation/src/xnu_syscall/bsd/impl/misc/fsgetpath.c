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

#include <darling/emulation/xnu_syscall/bsd/helper/xattr/appledouble.h>
#include <darling/emulation/xnu_syscall/bsd/impl/misc/fsgetpath.h>

#include <stdint.h>
#include <stdbool.h>
#include <sys/errno.h>
#include <sys/stat.h>
#include <sys/mman.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/dirent/getdirentries.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/readline.h>
#include <darling/emulation/xnu_syscall/bsd/helper/stat/guest_mount.h>
#include <darling/emulation/xnu_syscall/bsd/helper/stat/id_paths.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/impl/mman/mman.h>
#include <darling/emulation/xnu_syscall/bsd/impl/stat/fstat.h>
#include <darling/emulation/xnu_syscall/bsd/impl/stat/lstat.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>

extern __SIZE_TYPE__ strlen(const char* s);
extern char* strcpy(char* dest, const char* src);
extern void* memcpy(void* dest, const void* src, __SIZE_TYPE__ n);
extern void* malloc(__SIZE_TYPE__ len);
extern void free(void* ptr);

// XNU's fsgetpath() looks the object up by ID in the volume (VFS_VGET) and builds its path. Linux can't look a file up
// by inode number without privileges (open_by_handle_at() needs CAP_DAC_READ_SEARCH and a handle, not a number), and
// a search of the volume would take seconds on every ID that is gone. So only objects the process can name are found:
//  - those whose IDs stat(), lstat(), fstatat(), getattrlist(), fgetattrlist() or getattrlistbulk() gave it, at the
//    path they had then (see id_paths.c), also after it renamed them; also the parent directories whose IDs
//    ATTR_CMN_PARENTID gave it;
//  - one of those that was since given another name in the same directory, by reading that directory;
//  - its open descriptors and file mappings (a mapped file stays mapped after its descriptor is closed, as dyld does
//    with its shared cache), and the roots of the volumes the guest sees.
// Limits: an ID that the process got in another way (from readdir(), from fstat() of a descriptor closed since, or
// from another process) is not found. The remembered paths are the 1024 or so used last (fewer where they collide),
// of host paths shorter than DARLING_ID_PATH_MAX. At most FSGETPATH_DIR_LIMIT entries of a directory are read. An
// object moved to another directory, or with a renamed parent, by another process is not found.
// An object not found is ENOENT on a volume the guest sees, ENOTSUP otherwise (XNU's answer for an unknown
// volume).

#define FSGETPATH_OBJID_ROOT 2 // a volume's root directory, whatever the file system numbers it
#define FSGETPATH_PAGE_SIZE 4096
#define FSGETPATH_DIR_LIMIT 4096

#ifndef FSOPT_NOFIRMLINKPATH
#define FSOPT_NOFIRMLINKPATH 0x00000080
#endif
#ifndef FSOPT_ISREALFSID
#define FSOPT_ISREALFSID 0x00000100
#endif

struct fsgetpath_query
{
	uint32_t fsid;
	unsigned long long objid;
	char path[4096]; // the guest path, when found
};

static bool fsgetpath_matches(const struct fsgetpath_query* q, const darling_stat64_t* st)
{
	return (uint32_t) st->st_dev == q->fsid && (unsigned long long) st->st_ino == q->objid;
}

// `path` is a guest path; it names the object when it is still there under that name
static bool fsgetpath_try_path(struct fsgetpath_query* q, const char* path)
{
	darling_stat64_t st;

	if (strlen(path) >= sizeof(q->path))
		return false;
	if (sys_lstat64(path, &st) < 0 || !fsgetpath_matches(q, &st))
		return false;

	strcpy(q->path, path);
	return true;
}

static bool fsgetpath_try_host_path(struct fsgetpath_query* q, const char* host_path, const char* name)
{
	struct vchroot_unexpand_args* args;
	unsigned long len, name_len = strlen(name);
	bool found = false;

	args = (struct vchroot_unexpand_args*) malloc(sizeof(*args));
	if (args == NULL)
		return false;

	strcpy(args->path, host_path);
	if (vchroot_unexpand(args) == 0)
	{
		len = strlen(args->path);
		if (len + name_len + 2 <= sizeof(args->path))
		{
			if (name_len)
			{
				if (args->path[len - 1] != '/')
					args->path[len++] = '/';
				memcpy(args->path + len, name, name_len + 1);
			}
			found = fsgetpath_try_path(q, args->path);
		}
	}

	free(args);
	return found;
}

// The path remembered for the ID; when that no longer names the object, the other names in the same directory
static bool fsgetpath_from_id_paths(struct fsgetpath_query* q)
{
	char path[DARLING_ID_PATH_MAX];
	char dirents[4096];
	bool found = false;
	long fd, len;
	int slash = 0, read = 0;

	if (!darling_id_paths_get(q->fsid, q->objid, path))
		return false;
	if (fsgetpath_try_host_path(q, path, ""))
		return true;

	for (int i = 1; path[i]; i++)
	{
		if (path[i] == '/')
			slash = i;
	}
	path[slash ? slash : 1] = 0;

	fd = LINUX_SYSCALL(__NR_openat, LINUX_AT_FDCWD, path,
		LINUX_O_RDONLY | LINUX_O_DIRECTORY | LINUX_O_NOFOLLOW | LINUX_O_CLOEXEC, 0);
	if (fd < 0)
		return false;

	while (!found && read < FSGETPATH_DIR_LIMIT
		&& (len = LINUX_SYSCALL(__NR_getdents64, fd, dirents, sizeof(dirents))) > 0)
	{
		for (long pos = 0; !found && read < FSGETPATH_DIR_LIMIT && pos < len; read++)
		{
			struct linux_dirent64* de = (struct linux_dirent64*) &dirents[pos];
			const char* name = de->d_name;

			pos += de->d_reclen;
			if (de->d_ino == q->objid && !(name[0] == '.' && (name[1] == 0 || (name[1] == '.' && name[2] == 0))) &&
					!appledouble_entry_hidden(fd, name))
				found = fsgetpath_try_host_path(q, path, name);
		}
	}

	close_internal(fd);
	return found;
}

static bool fsgetpath_from_descriptors(struct fsgetpath_query* q)
{
	char dirents[4096];
	bool found = false;
	int len;
	long dfd;

	dfd = sys_open_nocancel("/proc/self/fd", BSD_O_RDONLY | BSD_O_DIRECTORY, 0);
	if (dfd < 0)
		return false;

	while (!found && (len = LINUX_SYSCALL(__NR_getdents64, dfd, dirents, sizeof(dirents))) > 0)
	{
		for (int pos = 0; !found && pos < len; )
		{
			struct linux_dirent64* de = (struct linux_dirent64*) &dirents[pos];
			struct vchroot_fdpath_args args;
			darling_stat64_t st;
			char path[4096];
			int fd;

			pos += de->d_reclen;
			if (de->d_name[0] < '0' || de->d_name[0] > '9')
				continue;

			fd = __simple_atoi(de->d_name, NULL);
			if (fd == dfd || sys_fstat64(fd, &st) < 0 || !fsgetpath_matches(q, &st))
				continue;

			args.fd = fd;
			args.path = path;
			args.maxlen = sizeof(path);
			if (vchroot_fdpath(&args) == 0)
				found = fsgetpath_try_path(q, path);
		}
	}

	close_internal(dfd);
	return found;
}

static bool fsgetpath_from_mappings(struct fsgetpath_query* q)
{
	struct rdline_buffer* buf;
	const char* line;
	bool found = false;
	long fd;

	buf = (struct rdline_buffer*) malloc(sizeof(*buf));
	if (buf == NULL)
		return false;

	fd = sys_open_nocancel("/proc/self/maps", BSD_O_RDONLY, 0);
	if (fd < 0)
	{
		free(buf);
		return false;
	}

	_readline_init(buf);
	while (!found && (line = _readline(fd, buf)) != NULL)
	{
		// start-end perms offset major:minor inode path
		const char* p = line;
		unsigned long long inode;
		struct vchroot_unexpand_args args;
		int field;

		for (field = 0; field < 4 && *p; field++)
		{
			while (*p && *p != ' ')
				p++;
			while (*p == ' ')
				p++;
		}
		if (field != 4)
			continue;

		// the host inode equals the guest one; skip the lines of other objects without a lookup
		inode = __simple_atoi(p, &p);
		if (inode != q->objid)
			continue;
		while (*p == ' ')
			p++;
		if (*p != '/' || strlen(p) >= sizeof(args.path))
			continue;

		strcpy(args.path, p);
		if (vchroot_unexpand(&args) == 0)
			found = fsgetpath_try_path(q, args.path);
	}

	close_internal(fd);
	free(buf);
	return found;
}

// A volume's root: it is the object asked for by its own ID, and by the ID every volume root has
static long fsgetpath_try_root(struct fsgetpath_query* q, const char* root)
{
	darling_stat64_t st;

	if (sys_lstat64(root, &st) < 0)
		return 0;
	if (q->objid != FSGETPATH_OBJID_ROOT && (unsigned long long) st.st_ino != q->objid)
		return 0;
	if (strlen(root) >= sizeof(q->path))
		return 0;

	strcpy(q->path, root);
	return 1;
}

// Looks at the roots of the volumes the guest sees, also the host's mounts below /Volumes/SystemRoot, which
// getfsstat() does not list. Returns 1 if found, 0 if the volume is known but the object is
// not found there, or a negative errno.
static long fsgetpath_from_volumes(struct fsgetpath_query* q)
{
	struct bsd_statfs64* list;
	long count, i;
	long result = -ENOTSUP;
	unsigned long length;

	count = guest_mount_list(NULL, 0);
	if (count <= 0)
		return -ENOTSUP;

	// Mapped rather than allocated: the list grows with the number of mounts, and dyld, which calls this for every
	// program it starts, only has a small fixed pool behind malloc() at that point.
	length = count * sizeof(*list);
	list = sys_mmap(NULL, length, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	if ((unsigned long) list > -4096ul)
		return -ENOMEM;

	count = guest_mount_list(list, length);
	for (i = 0; i < count; i++)
	{
		if ((uint32_t) list[i].f_fsid != q->fsid)
			continue;
		result = fsgetpath_try_root(q, list[i].f_mntonname);
		if (result == 1)
			break;
	}

	sys_munmap(list, length);

	if (result == -ENOTSUP)
	{
		char root[1024];

		if (guest_mount_find_unlisted(q->fsid, root, sizeof(root)))
			result = fsgetpath_try_root(q, root);
	}

	return result;
}

static long fsgetpath_common(char* buf, unsigned long size, const void* fsid, unsigned long long objid,
		unsigned int options)
{
	struct fsgetpath_query* q;
	long result;
	unsigned long len;

	if (options & ~(FSOPT_NOFIRMLINKPATH | FSOPT_ISREALFSID))
		return -EINVAL;
	if (fsid == NULL)
		return -EFAULT;
	if (size > FSGETPATH_PAGE_SIZE)
		return -EINVAL;
	// macOS 10.14 answers a size of 0 with ENOMEM (its buffer allocation fails), later versions with EINVAL
	if (size == 0 || buf == NULL)
		return -ENOMEM;

	q = (struct fsgetpath_query*) malloc(sizeof(*q));
	if (q == NULL)
		return -ENOMEM;

	q->fsid = ((const uint32_t*) fsid)[0];
	q->objid = objid;

	if (objid != FSGETPATH_OBJID_ROOT
		&& (fsgetpath_from_id_paths(q) || fsgetpath_from_descriptors(q) || fsgetpath_from_mappings(q)))
		result = 1;
	else
	{
		result = fsgetpath_from_volumes(q);
		if (result == 0)
			result = -ENOENT;
	}

	if (result == 1)
	{
		len = strlen(q->path) + 1;
		if (len > size)
			result = -ENOSPC;
		else
		{
			memcpy(buf, q->path, len);
			// like XNU, the length includes the terminating NUL
			result = len;
		}
	}

	free(q);
	return result;
}

long sys_fsgetpath(char* buf, unsigned long size, const void* fsid, unsigned long long objid)
{
	return fsgetpath_common(buf, size, fsid, objid, 0);
}

long sys_fsgetpath_ext(char* buf, unsigned long size, const void* fsid, unsigned long long objid,
		unsigned int options)
{
	return fsgetpath_common(buf, size, fsid, objid, options);
}
