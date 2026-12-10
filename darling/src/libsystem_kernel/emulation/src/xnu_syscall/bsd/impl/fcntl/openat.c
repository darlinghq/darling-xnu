#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/openat.h>

#include <sys/fcntl.h>

#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bsdthread/cancelable.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/nofile_limit.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bpf/bpf_device.h>

#include <darlingserver/rpc.h>

#ifndef O_NOFOLLOW
#	define O_NOFOLLOW 0x0100
#endif
#ifndef O_CLOEXEC
#	define O_CLOEXEC 0x1000000
#endif
#ifndef O_DIRECTORY
#	define O_DIRECTORY 0x100000
#endif

extern int strcmp(const char *s1, const char *s2);
extern char* strcpy(char* dst, const char* src);
extern char* strstr(const char* haystack, const char* needle);

// O_SYMLINK opens the object itself; unlike what its name suggests it only differs from a plain open when the object
// is a symlink (observed on macOS 26.7.3: a regular file or directory opened with O_SYMLINK can be read, written
// and fstat'ed as usual, a symlink can only be fstat'ed and read fails with EPERM). The O_PATH descriptor we need
// for a symlink can't be read, written or have its xattrs read (EBADF), so a regular file or directory is reopened
// through /proc/self/fd with the access asked for (O_PATH kept if that fails, e.g. EACCES or a directory opened for
// writing). Test: libsystem_kernel_path_flags.c.
#ifndef LINUX_O_PATH
#	define LINUX_O_PATH 0x200000
#endif
static int reopen_non_symlink(int pfd, int linux_flags)
{
	struct linux_stat st;
	long r;
#ifdef __NR_fstat64
	r = LINUX_SYSCALL(__NR_fstat64, pfd, &st);
#else
	r = LINUX_SYSCALL(__NR_fstat, pfd, &st);
#endif
	if (r < 0)
		return pfd;
	unsigned int fmt = st.st_mode & 0170000;
	if (fmt != 0100000 && fmt != 0040000) // S_IFREG, S_IFDIR
		return pfd;
	char path[32];
	__simple_sprintf(path, "/proc/self/fd/%d", pfd);
	int nfd = LINUX_SYSCALL(__NR_openat, LINUX_AT_FDCWD, path, linux_flags & ~(LINUX_O_PATH | LINUX_O_NOFOLLOW), 0);
	if (nfd < 0)
		return pfd;
	// the caller must get the descriptor number open() chose (the lowest free one), so the new file replaces the
	// O_PATH descriptor in place
	// (if dup3 fails the O_PATH descriptor stays, as when the reopen fails)
	LINUX_SYSCALL(__NR_dup3, nfd, pfd, (linux_flags & LINUX_O_CLOEXEC) ? LINUX_O_CLOEXEC : 0);
	LINUX_SYSCALL(__NR_close, nfd);
	return pfd;
}

long sys_openat(int fd, const char* filename, int flags, unsigned int mode)
{
	CANCELATION_POINT();
	return sys_openat_common(fd, filename, flags, mode, true);
}

long sys_openat_nocancel(int fd, const char* filename, int flags, unsigned int mode)
{
	return sys_openat_common(fd, filename, flags, mode, false);
}

static int host_file_stat(int fd, struct linux_stat* status)
{
#ifdef __NR_fstat64
	return LINUX_SYSCALL(__NR_fstat64, fd, status);
#else
	return LINUX_SYSCALL(__NR_fstat, fd, status);
#endif
}

static int check_authenticated_volume(uint64_t device)
{
	// Linux's anonymous superblocks are never block devices.
	unsigned int major = ((device >> 8) & 0xfff) | ((device >> 32) & ~0xfffU);
	if (!major) {
		return 0;
	}

	// Use a read-only open as the compatibility default when no mapped
	// device can be identified. Some Darling namespaces hide proc devices.
	int devices = LINUX_SYSCALL(__NR_openat, LINUX_AT_FDCWD, "/proc/devices", LINUX_O_RDONLY | LINUX_O_CLOEXEC, 0);
	if (devices < 0) {
		return 0;
	}
	char buffer[4096];
	size_t length = 0;
	int nread;
	do {
		nread = LINUX_SYSCALL(__NR_read, devices, buffer + length, sizeof(buffer) - length);
		if (nread > 0) {
			length += nread;
		}
	} while (nread > 0 && length < sizeof(buffer));
	LINUX_SYSCALL(__NR_close, devices);
	if (nread < 0 || length == sizeof(buffer)) {
		return 0;
	}
	buffer[length] = '\0';
	const char* block = strstr(buffer, "\nBlock devices:\n");
	if (!block) {
		return 0;
	}
	const char* mapper = strstr(block, " device-mapper\n");
	if (mapper) {
		const char* digits = mapper;
		while (digits > block && digits[-1] >= '0' && digits[-1] <= '9') {
			--digits;
		}
		unsigned int mapper_major = 0;
		while (digits < mapper) {
			mapper_major = mapper_major * 10 + (*digits++ - '0');
		}
		if (mapper_major == major) {
			return -ENOTSUP;
		}
	}
	return 0;
}

long sys_openat_dprotected_np(int fd, const char* path, int flags, int protection_class,
                              int dpflags, int mode, int authfd)
{
	if (!(dpflags & O_DP_AUTHENTICATE)) {
		return sys_openat_nocancel(fd, path, flags, mode);
	}
	if ((flags & (O_CREAT | O_TRUNC)) || (flags & O_ACCMODE) != O_RDONLY) {
		return -EINVAL;
	}
	struct linux_stat reference;
	if (authfd != AUTH_OPEN_NOAUTHFD && host_file_stat(authfd, &reference) < 0) {
		return -EBADF;
	}

	int file = sys_openat_nocancel(fd, path, flags, 0);
	if (file < 0) {
		return file;
	}
	struct linux_stat opened;
	int result = host_file_stat(file, &opened);
	if (result < 0) {
		result = errno_linux_to_bsd(result);
	} else if (authfd != AUTH_OPEN_NOAUTHFD && opened.st_dev != reference.st_dev) {
		result = -EAUTH;
	} else {
		result = check_authenticated_volume(opened.st_dev);
	}
	if (result < 0) {
		LINUX_SYSCALL(__NR_close, file);
		return result;
	}
	return file;
}

long sys_openat_common(int fd, const char* filename, int flags, unsigned int mode, bool cancelable)
{
	int ret, linux_flags;
	if (!filename)
		return -EFAULT;

	linux_flags = oflags_bsd_to_linux(flags);

	if (sizeof(void*) == 4)
	{
		linux_flags |= LINUX_O_LARGEFILE;
	}

	// XNU /dev/random behaves like Linux /dev/urandom
	if (strcmp(filename, "/dev/random") == 0)
		filename = "/dev/urandom";
	// Expected by launchd and CF
	else if (strcmp(filename, "/dev/autofs_nowait") == 0)
		filename = "/dev/null";
	else if (strcmp(filename, "/dev/console") == 0) {
		// redirect console output to darlingserver
		int err = dserver_rpc_console_open(&ret);
		if (err < 0) {
			__simple_printf("dserver_rpc_console_open failed internally: %d", err);
			__simple_abort();
		}
		if (err > 0) {
			ret = errno_linux_to_bsd(-err);
		}
		return nofile_limit_check_new(ret);
	}

	struct vchroot_expand_args vc;
	// O_EXCL together with O_CREAT never follows a final symbolic link: a dangling or live link
	// makes the call fail with EEXIST (POSIX open(2)) instead of creating or opening its target.
	// Resolving the link here would hide it from the kernel.
	bool exclusive_create = (flags & BSD_O_CREAT) && (flags & BSD_O_EXCL);
	vc.flags = (flags & BSD_O_SYMLINK || flags & BSD_O_NOFOLLOW || exclusive_create) ? 0 : VCHROOT_FOLLOW;
	vc.dfd = atfd(fd);

	strcpy(vc.path, filename);
	ret = vchroot_expand(&vc);
	if (ret < 0) {
		return errno_linux_to_bsd(ret);
	}

	// /dev/bpfN has no Linux counterpart; it is emulated on packet sockets.
	int bpf_minor = bpf_device_minor(vc.path);
	if (bpf_minor >= 0)
		return bpf_device_open(bpf_minor, flags);

	// when we're given O_SYMLINK, `oflags_bsd_to_linux` translates it into
	// O_NOFOLLOW and O_PATH
	// this is the only way to open the symlink itself on Linux
	// unfortunately, this presents additional challenges
	// only a select few Linux syscalls support O_PATH descriptors, which means
	// that for other syscalls, we either have to check for this and use an
	// `l` variant (e.g. `llistxattr` instead of `listxatrr`) or we're screwed

	ret = LINUX_SYSCALL_C(cancelable, __NR_openat, vc.dfd, vc.path, linux_flags, mode);
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);
	else if (linux_flags & LINUX_O_PATH)
		ret = reopen_non_symlink(ret, linux_flags);

	return nofile_limit_check_new(ret);
}
