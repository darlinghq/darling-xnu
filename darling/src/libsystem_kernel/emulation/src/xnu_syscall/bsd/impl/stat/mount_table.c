#include <darling/emulation/common/internal_fd.h>
#include <darling/emulation/xnu_syscall/bsd/impl/stat/mount_table.h>

#include <sys/errno.h>
#include <sys/mman.h>
#include <libsimple/lock.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/common/guarded/table.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/impl/mman/mman.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>

extern char *strtok_r(char *str, const char *delim, char **saveptr);
extern __SIZE_TYPE__ strlcpy(char* dst, const char* src, __SIZE_TYPE__ size);
extern __SIZE_TYPE__ strlen(const char* str);
extern int strcmp(const char* s1, const char* s2);
extern int strncmp(const char* s1, const char* s2, __SIZE_TYPE__ len);
extern void* memcpy(void* dst, const void* src, __SIZE_TYPE__ n);

#define LINUX_POLLPRI 0x002
#define LINUX_POLLERR 0x008
#define LINUX_POLLNVAL 0x020

LINUX_ABI_BEGIN
struct linux_pollfd {
	int fd;
	short events;
	short revents;
};
LINUX_ABI_END

//
// statfs() and fstatfs() look up the mount containing a path in
// /proc/self/mounts. The table rarely changes, so it is kept between calls,
// split into its fields (one fstatfs() goes through it three times), and so is
// the descriptor: Linux reports POLLPRI (and POLLERR) on an open
// /proc/self/mounts after a mount or unmount (see proc(5)), so the text is read
// again exactly when the table has changed.
//
// The descriptor is guarded against being closed by the program and is closed in
// a forked child (whose open file description would otherwise be shared with the
// parent, and with it the change notification). In dyld, or if the descriptor
// can't be guarded, the table is read for every lookup as before.
//

static libsimple_lock_t mount_table_lock = LIBSIMPLE_LOCK_INITIALIZER;
static int mount_table_fd = -1;
static int mount_table_valid = 0;
static char* mount_table_text = NULL;
static size_t mount_table_length = 0;
static size_t mount_table_capacity = 0;

// a mount; the strings are in mount_table_text
struct mount_entry
{
	char* from;
	char* on;
	char* type;
	const char* options;
	size_t on_length;
};
static struct mount_entry* mount_entries = NULL;
static size_t mount_entry_count = 0;
static size_t mount_entry_capacity = 0;

#ifndef VARIANT_DYLD
// called for the guarded descriptor in a forked child
static void mount_table_forget(int fd)
{
	close_internal(fd);
	mount_table_fd = -1;
	mount_table_valid = 0;
	// another thread may have been replacing the buffers during the fork; start with new ones
	mount_table_text = NULL;
	mount_table_capacity = 0;
	mount_entries = NULL;
	mount_entry_capacity = 0;
	libsimple_lock_init(&mount_table_lock);
}
#endif

static long mount_table_grow_locked(void)
{
	size_t capacity = mount_table_capacity ? mount_table_capacity * 2 : 16384;
	// mapped rather than allocated: libsystem_kernel sits below malloc
	char* text = sys_mmap(NULL, capacity, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);

	if ((unsigned long) text > -4096ul)
		return -ENOMEM;

	if (mount_table_text != NULL)
	{
		memcpy(text, mount_table_text, mount_table_length);
		sys_munmap(mount_table_text, mount_table_capacity);
	}

	mount_table_text = text;
	mount_table_capacity = capacity;
	return 0;
}

// /proc/self/mounts writes space, tab, newline and backslash in a field as
// a backslash and three octal digits (\040 for a space). Decode in place.
static void mount_table_unescape(char* field)
{
	char* out = field;

	for (const char* in = field; *in; )
	{
		if (in[0] == '\\'
			&& in[1] >= '0' && in[1] <= '7'
			&& in[2] >= '0' && in[2] <= '7'
			&& in[3] >= '0' && in[3] <= '7')
		{
			*out++ = (char) (((in[1] - '0') << 6) | ((in[2] - '0') << 3) | (in[3] - '0'));
			in += 4;
		}
		else
			*out++ = *in++;
	}
	*out = 0;
}

// splits the text just read into mount_entries, in place
static long mount_table_split_locked(void)
{
	size_t lines = 1;
	char* next;

	for (size_t i = 0; i < mount_table_length; i++)
		lines += mount_table_text[i] == '\n';

	mount_entry_count = 0;
	if (lines > mount_entry_capacity)
	{
		struct mount_entry* entries = sys_mmap(NULL, lines * sizeof(*entries), PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);

		if ((unsigned long) entries > -4096ul)
			return -ENOMEM;
		if (mount_entries != NULL)
			sys_munmap(mount_entries, mount_entry_capacity * sizeof(*entries));
		mount_entries = entries;
		mount_entry_capacity = lines;
	}

	// the reader always leaves room for this
	mount_table_text[mount_table_length] = 0;

	for (char* line = strtok_r(mount_table_text, "\n", &next); line != NULL; line = strtok_r(NULL, "\n", &next))
	{
		struct mount_entry* entry = &mount_entries[mount_entry_count];
		char* field;

		entry->from = strtok_r(line, " ", &field);
		entry->on = entry->from ? strtok_r(NULL, " ", &field) : NULL;
		entry->type = entry->on ? strtok_r(NULL, " ", &field) : NULL;
		if (entry->type == NULL)
			continue;
		entry->options = strtok_r(NULL, " ", &field);
		if (entry->options == NULL)
			entry->options = "";
		mount_table_unescape(entry->from);
		mount_table_unescape(entry->on);
		entry->on_length = strlen(entry->on);
		mount_entry_count++;
	}
	return 0;
}

static long mount_table_read_locked(int fd)
{
	long ret;

	ret = LINUX_SYSCALL(__NR_lseek, fd, 0, 0 /* SEEK_SET */);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	mount_table_length = 0;
	for (;;)
	{
		if (mount_table_length == mount_table_capacity)
		{
			ret = mount_table_grow_locked();
			if (ret < 0)
				return ret;
		}

		ret = LINUX_SYSCALL(__NR_read, fd, mount_table_text + mount_table_length, mount_table_capacity - mount_table_length);
		if (ret == -LINUX_EINTR)
			continue;
		if (ret < 0)
			return errno_linux_to_bsd(ret);
		if (ret == 0)
			break;

		mount_table_length += ret;
	}

	ret = mount_table_split_locked();
	mount_table_valid = ret == 0;
	return ret;
}

// makes sure the cached table is current; returns 0 or a negative BSD errno
static long mount_table_update_locked(void)
{
	if (mount_table_fd >= 0)
	{
		struct linux_pollfd pfd = { .fd = mount_table_fd, .events = LINUX_POLLPRI, .revents = 0 };
		long ret;
#if defined(__NR_poll)
		ret = LINUX_SYSCALL(__NR_poll, &pfd, 1, 0);
#else
		// __NR_poll is unavailable (arm64); a zero timeout is the same as an
		// immediately expiring ppoll().
		struct { long tv_sec; long tv_nsec; } timeout_ts = { 0, 0 };
		ret = LINUX_SYSCALL(__NR_ppoll, &pfd, 1, &timeout_ts, NULL);
#endif

		if (ret > 0 && (pfd.revents & LINUX_POLLNVAL))
		{
			// the descriptor is gone after all (e.g. replaced with dup2); start over
			guard_table_remove(mount_table_fd);
			mount_table_fd = -1;
			mount_table_valid = 0;
		}
		else if (ret > 0 && (pfd.revents & (LINUX_POLLPRI | LINUX_POLLERR)))
		{
			mount_table_valid = 0;
		}
	}

	if (mount_table_fd < 0)
	{
		int fd = sys_open_nocancel("/proc/self/mounts", BSD_O_RDONLY | BSD_O_CLOEXEC, 0);
		if (fd < 0)
			return fd;
		// not one of the descriptors a program counts on
		fd = darling_internal_fd(fd);

#ifdef VARIANT_DYLD
		// dyld's copy of this code has its own guard table, which the program's
		// close() does not consult, so don't leave a descriptor behind
		if (1)
#else
		guard_entry_options_t options = { .close = mount_table_forget };
		if (guard_table_add(fd, guard_flag_prevent_close | guard_flag_close_on_fork, &options) != 0)
#endif
		{
			// can't keep it open; read the table just for this lookup
			long ret = mount_table_read_locked(fd);
			close_internal(fd);
			mount_table_valid = 0;
			return ret < 0 ? ret : 1;
		}

		mount_table_fd = fd;
		mount_table_valid = 0;
	}

	if (!mount_table_valid)
		return mount_table_read_locked(mount_table_fd);

	return 0;
}

// whether the mount point "mnt" (of length "len") contains "path"
static int mount_table_contains(const char* mnt, size_t len, const char* path)
{
	if (strncmp(mnt, path, len) != 0)
		return 0;
	// "/home" contains "/home" and "/home/a", but not "/homework"
	return len == 1 || path[len] == 0 || path[len] == '/';
}

long mount_table_lookup(const char* path, char* mnton, size_t mnton_size,
	char* fstype, size_t fstype_size, char* mntfrom, size_t mntfrom_size)
{
	long ret;
	const struct mount_entry* found = NULL;

	mnton[0] = 0;
	fstype[0] = 0;
	mntfrom[0] = 0;

	libsimple_lock_lock(&mount_table_lock);

	ret = mount_table_update_locked();
	if (ret < 0)
		goto out;
	ret = 0;

	// the mount point is the longest one that is a prefix of the path; of equal ones the last (the topmost)
	for (size_t i = 0; i < mount_entry_count; i++)
	{
		const struct mount_entry* entry = &mount_entries[i];

		if ((found == NULL || entry->on_length >= found->on_length)
			&& mount_table_contains(entry->on, entry->on_length, path))
			found = entry;
	}

	if (found != NULL)
	{
		strlcpy(mnton, found->on, mnton_size);
		strlcpy(fstype, found->type, fstype_size);
		strlcpy(mntfrom, found->from, mntfrom_size);
	}

out:
	libsimple_lock_unlock(&mount_table_lock);
	return ret;
}

long mount_table_enumerate(mount_table_visitor visit, void* context)
{
	long ret;

	libsimple_lock_lock(&mount_table_lock);

	ret = mount_table_update_locked();
	if (ret < 0)
		goto out;
	ret = 0;

	for (size_t i = 0; i < mount_entry_count; i++)
	{
		const struct mount_entry* entry = &mount_entries[i];
		size_t later = i + 1;

		// a later mount on the same mount point covers this one
		while (later < mount_entry_count && strcmp(mount_entries[later].on, entry->on) != 0)
			later++;
		if (later < mount_entry_count)
			continue;

		ret = visit(context, entry->on, entry->type, entry->from, entry->options);
		if (ret != 0)
			break;
	}

out:
	libsimple_lock_unlock(&mount_table_lock);
	return ret;
}

long mount_table_mount_at(const char* host_mount_point, char* fstype, size_t fstype_size,
	char* options, size_t options_size)
{
	long ret;

	fstype[0] = 0;
	options[0] = 0;

	libsimple_lock_lock(&mount_table_lock);

	ret = mount_table_update_locked();
	if (ret < 0)
		goto out;

	// of several mounts on the same mount point the last one is on top
	ret = -EINVAL;
	for (size_t i = mount_entry_count; i-- > 0;)
	{
		if (strcmp(mount_entries[i].on, host_mount_point) != 0)
			continue;

		strlcpy(fstype, mount_entries[i].type, fstype_size);
		strlcpy(options, mount_entries[i].options, options_size);
		ret = 0;
		break;
	}

out:
	libsimple_lock_unlock(&mount_table_lock);
	return ret;
}
