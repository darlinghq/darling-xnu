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

#include <darling/emulation/xnu_syscall/bsd/impl/misc/fsgetpath.h>

#include <stdint.h>
#include <stdbool.h>
#include <sys/errno.h>
#include <sys/stat.h>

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
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/impl/stat/fstat.h>
#include <darling/emulation/xnu_syscall/bsd/impl/stat/lstat.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>

extern __SIZE_TYPE__ strlen(const char* s);
extern char* strcpy(char* dest, const char* src);
extern int strcmp(const char* a, const char* b);
extern void* memcpy(void* dest, const void* src, __SIZE_TYPE__ n);
extern void* malloc(__SIZE_TYPE__ len);
extern void free(void* ptr);

// XNU's fsgetpath() looks the object up by ID in the volume (VFS_VGET) and builds its path. Linux can't look a file up
// by inode number without privileges (open_by_handle_at() needs CAP_DAC_READ_SEARCH and a handle, not a number), so
// the path is found in this order:
//  - the process's open descriptors and file mappings (a mapped file stays mapped after its descriptor is closed, as
//    dyld does with its shared cache), and the roots of the volumes the guest sees;
//  - a search of the volume's directory tree; on the root volume also of the folders that a user's Desktop, Documents,
//    Downloads, Movies, Music, Pictures and Public lead to where they are symbolic links (to the host's folders).
// Limits of the search: it reads at most FSGETPATH_SEARCH_LIMIT directory entries; directories the process can't read
// are left out (their objects are ENOENT here, EACCES on macOS); symbolic links are not followed otherwise, so host
// files that are reachable only below /Volumes/SystemRoot or through LinuxHome are not found; with several hard links, the path is that
// of whichever link is found first; a lookup of an ID that no object has reads the whole tree.
// An object found nowhere is ENOENT on a volume the guest sees, ENOTSUP otherwise (XNU's answer for an unknown
// volume).

#define FSGETPATH_OBJID_ROOT 2 // a volume's root directory, whatever the file system numbers it
#define FSGETPATH_PAGE_SIZE 4096
#define FSGETPATH_SEARCH_LIMIT 2000000
#define FSGETPATH_DIRENTS_SIZE 16384
#define FSGETPATH_DT_DIR 4
#define FSGETPATH_DT_LNK 10
#define FSGETPATH_DT_UNKNOWN 0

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
	unsigned long budget; // directory entries the search may still read
};

// A stack of strings; each one is followed by its length, so the last one can be taken off.
struct fsgetpath_stack
{
	char* data;
	unsigned long used, size;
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

static bool fsgetpath_push(struct fsgetpath_stack* stack, const char* first, const char* second)
{
	unsigned long first_len = strlen(first), second_len = strlen(second);
	unsigned long len = first_len + (first_len && second_len ? 1 : 0) + second_len;
	unsigned long need = stack->used + len + 1 + sizeof(unsigned short);
	char* out;

	if (len >= 4096)
		return false;
	if (need > stack->size)
	{
		unsigned long size = stack->size ? stack->size * 2 : 16384;
		char* data;

		while (size < need)
			size *= 2;
		data = (char*) malloc(size);
		if (data == NULL)
			return false;
		if (stack->used)
			memcpy(data, stack->data, stack->used);
		free(stack->data);
		stack->data = data;
		stack->size = size;
	}

	out = stack->data + stack->used;
	memcpy(out, first, first_len);
	if (first_len && second_len)
		out[first_len++] = '/';
	memcpy(out + first_len, second, second_len);
	out[len] = 0;
	unsigned short stored = len;
	memcpy(out + len + 1, &stored, sizeof(stored));
	stack->used = need;
	return true;
}

static bool fsgetpath_pop(struct fsgetpath_stack* stack, char* out)
{
	unsigned short len;

	if (stack->used == 0)
		return false;
	memcpy(&len, stack->data + stack->used - sizeof(len), sizeof(len));
	stack->used -= len + 1 + sizeof(len);
	memcpy(out, stack->data + stack->used, len + 1);
	return true;
}

// Writes "<prefix>/<relative>/<name>" to `out` (4096 bytes), leaving out empty parts after the prefix
static bool fsgetpath_join(char* out, const char* prefix, const char* relative, const char* name)
{
	const char* parts[] = { relative, name };
	unsigned long len = strlen(prefix);

	if (len >= 4096)
		return false;
	memcpy(out, prefix, len);
	for (int i = 0; i < 2; i++)
	{
		unsigned long part_len = strlen(parts[i]);

		if (part_len == 0)
			continue;
		if (len + 1 + part_len >= 4096)
			return false;
		out[len++] = '/';
		memcpy(out + len, parts[i], part_len);
		len += part_len;
	}
	if (len == 0)
		out[len++] = '/';
	out[len] = 0;
	return true;
}

// one of the folders macOS creates in a home folder, which Darling links to the host's
static bool fsgetpath_is_home_folder(const char* name)
{
	static const char* const folders[] = { "Desktop", "Documents", "Downloads", "Movies", "Music", "Pictures", "Public" };

	for (int i = 0; i < sizeof(folders) / sizeof(folders[0]); i++)
	{
		if (strcmp(name, folders[i]) == 0)
			return true;
	}
	return false;
}

// "Users/<name>", a user's home folder relative to the guest root
static bool fsgetpath_is_home(const char* relative)
{
	int slashes = 0;

	for (const char* p = relative; *p; p++)
		slashes += *p == '/';
	return slashes == 1 && relative[0] == 'U' && relative[1] == 's' && relative[2] == 'e' && relative[3] == 'r'
		&& relative[4] == 's' && relative[5] == '/';
}

static long fsgetpath_host_stat(long fd, unsigned int* dev, unsigned long long* ino)
{
	struct linux_stat st;
	long ret;

#ifdef __NR_fstat64
	ret = LINUX_SYSCALL(__NR_fstat64, fd, &st);
#else
	ret = LINUX_SYSCALL(__NR_fstat, fd, &st);
#endif
	if (ret < 0)
		return ret;
	*dev = st.st_dev;
	*ino = st.st_ino;
	return 0;
}

// Searches the tree of the directory at the guest path `top` for the object, directory by directory, staying on the
// queried volume. With `homes`, the links of a user's home folders are added to it.
static bool fsgetpath_search_tree(struct fsgetpath_query* q, const char* top, struct fsgetpath_stack* homes)
{
	struct vchroot_expand_args* args;
	struct fsgetpath_stack pending = { 0 };
	char* buffers;
	char* dirents;
	char* relative;
	char* candidate;
	const char* prefix = (top[0] == '/' && top[1] == 0) ? "" : top;
	long root_fd = -1;
	bool found = false;

	args = (struct vchroot_expand_args*) malloc(sizeof(*args));
	buffers = (char*) malloc(FSGETPATH_DIRENTS_SIZE + 2 * 4096);
	if (args == NULL || buffers == NULL || strlen(top) >= sizeof(args->path))
		goto out;
	dirents = buffers;
	relative = buffers + FSGETPATH_DIRENTS_SIZE;
	candidate = relative + 4096;

	args->flags = VCHROOT_FOLLOW;
	args->dfd = -100;
	strcpy(args->path, top);
	if (vchroot_expand(args) < 0)
		goto out;
	root_fd = LINUX_SYSCALL(__NR_openat, LINUX_AT_FDCWD, args->path,
		LINUX_O_RDONLY | LINUX_O_DIRECTORY | LINUX_O_CLOEXEC, 0);
	if (root_fd < 0 || !fsgetpath_push(&pending, "", ""))
		goto out;

	while (!found && q->budget > 0 && fsgetpath_pop(&pending, relative))
	{
		unsigned int dev;
		unsigned long long ino;
		long fd, len;

		fd = LINUX_SYSCALL(__NR_openat, root_fd, relative[0] ? relative : ".",
			LINUX_O_RDONLY | LINUX_O_DIRECTORY | LINUX_O_NOFOLLOW | LINUX_O_CLOEXEC, 0);
		if (fd < 0)
			continue;
		if (fsgetpath_host_stat(fd, &dev, &ino) < 0 || dev != q->fsid)
		{
			close_internal(fd);
			continue;
		}
		// a directory's own inode, which its entry in the parent need not show (overlayfs merged directories)
		if (ino == q->objid && fsgetpath_join(candidate, prefix, relative, ""))
			found = fsgetpath_try_path(q, candidate);

		while (!found && q->budget > 0
			&& (len = LINUX_SYSCALL(__NR_getdents64, fd, dirents, FSGETPATH_DIRENTS_SIZE)) > 0)
		{
			for (long pos = 0; !found && q->budget > 0 && pos < len; )
			{
				struct linux_dirent64* de = (struct linux_dirent64*) &dirents[pos];
				const char* name = de->d_name;

				pos += de->d_reclen;
				if (name[0] == '.' && (name[1] == 0 || (name[1] == '.' && name[2] == 0)))
					continue;
				q->budget--;

				if (de->d_ino == q->objid && fsgetpath_join(candidate, prefix, relative, name))
					found = fsgetpath_try_path(q, candidate);
				if (de->d_type == FSGETPATH_DT_DIR || de->d_type == FSGETPATH_DT_UNKNOWN)
					fsgetpath_push(&pending, relative, name);
				else if (de->d_type == FSGETPATH_DT_LNK && homes != NULL && fsgetpath_is_home(relative)
					&& fsgetpath_is_home_folder(name)
					&& fsgetpath_join(candidate, "", relative, name))
					fsgetpath_push(homes, "", candidate);
			}
		}
		close_internal(fd);
	}

out:
	if (root_fd >= 0)
		close_internal(root_fd);
	free(pending.data);
	free(buffers);
	free(args);
	return found;
}

// The search of one volume, mounted at the guest path `mnton`
static bool fsgetpath_search_volume(struct fsgetpath_query* q, const char* mnton)
{
	struct fsgetpath_stack homes = { 0 };
	bool root = mnton[0] == '/' && mnton[1] == 0;
	bool found = fsgetpath_search_tree(q, mnton, root ? &homes : NULL);
	struct vchroot_expand_args* args;
	char* link;

	args = (struct vchroot_expand_args*) malloc(sizeof(*args));
	link = (char*) malloc(4096);
	while (!found && args != NULL && link != NULL && q->budget > 0 && fsgetpath_pop(&homes, link))
	{
		struct vchroot_unexpand_args* target;

		// the folder the link leads to, by its own guest path, as macOS returns paths without symbolic links
		args->flags = VCHROOT_FOLLOW;
		args->dfd = -100;
		strcpy(args->path, link);
		if (vchroot_expand(args) < 0)
			continue;
		target = (struct vchroot_unexpand_args*) malloc(sizeof(*target));
		if (target == NULL)
			break;
		strcpy(target->path, args->path);
		if (vchroot_unexpand(target) == 0)
			found = fsgetpath_search_tree(q, target->path, NULL);
		free(target);
	}

	free(link);
	free(args);
	free(homes.data);
	return found;
}

// Looks at the roots of the volumes the guest sees and then searches the volume. Returns 1 if found, 0 if the volume
// is known but the object is not found there, or a negative errno.
static long fsgetpath_from_volumes(struct fsgetpath_query* q)
{
	struct bsd_statfs64* list;
	long count, i;
	long result = -ENOTSUP;

	count = guest_mount_list(NULL, 0);
	if (count <= 0)
		return -ENOTSUP;

	list = (struct bsd_statfs64*) malloc(count * sizeof(*list));
	if (list == NULL)
		return -ENOMEM;

	count = guest_mount_list(list, count * sizeof(*list));
	for (i = 0; i < count; i++)
	{
		darling_stat64_t st;

		if ((uint32_t) list[i].f_fsid != q->fsid)
			continue;
		result = 0;

		if (sys_lstat64(list[i].f_mntonname, &st) < 0)
			continue;
		if (q->objid == FSGETPATH_OBJID_ROOT || (unsigned long long) st.st_ino == q->objid)
		{
			if (strlen(list[i].f_mntonname) < sizeof(q->path))
			{
				strcpy(q->path, list[i].f_mntonname);
				result = 1;
				break;
			}
		}
		if (q->objid != FSGETPATH_OBJID_ROOT && fsgetpath_search_volume(q, list[i].f_mntonname))
		{
			result = 1;
			break;
		}
	}

	free(list);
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
	q->budget = FSGETPATH_SEARCH_LIMIT;

	if (objid != FSGETPATH_OBJID_ROOT && (fsgetpath_from_descriptors(q) || fsgetpath_from_mappings(q)))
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
