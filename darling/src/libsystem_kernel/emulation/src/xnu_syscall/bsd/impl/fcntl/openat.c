#include <darling/emulation/xnu_syscall/bsd/helper/xattr/rsrc_fork.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/openat.h>

#include <sys/fcntl.h>

#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/common/linux_abi.h>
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
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/common/xsym.h>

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

// O_SYMLINK opens the object itself; unlike what its name suggests it only differs from a plain open when the object
// is a symlink (observed on macOS 26.7.3: a regular file or directory opened with O_SYMLINK can be read, written
// and fstat'ed as usual, a symlink can only be fstat'ed and read fails with EPERM). The O_PATH descriptor we need
// for a symlink can't be read, written or have its xattrs read (EBADF), so a regular file or directory is reopened
// through /proc/self/fd with the access asked for (O_PATH kept if that fails, e.g. EACCES or a directory opened for
// writing). Test: libsystem_kernel_path_flags.c.
// O_EXEC and O_SEARCH come here too: their descriptor stays O_PATH only if it cannot be opened as asked.
#ifndef LINUX_O_PATH
#	define LINUX_O_PATH 0x200000
#endif
static int host_file_stat(int fd, struct linux_stat* status)
{
#ifdef __NR_fstat64
	return LINUX_SYSCALL(__NR_fstat64, fd, status);
#else
	return LINUX_SYSCALL(__NR_fstat, fd, status);
#endif
}

static int reopen_non_symlink(int pfd, int linux_flags)
{
	struct linux_stat st;
	if (host_file_stat(pfd, &st) < 0)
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

#define LINUX_RESOLVE_NO_SYMLINKS 0x04
#define LINUX_RESOLVE_BENEATH 0x08
#define LINUX_X_OK 1
#define LINUX_LOCK_SH 1
#define LINUX_LOCK_EX 2
#define LINUX_LOCK_NB 4

LINUX_ABI_BEGIN
struct linux_open_how { unsigned long long flags, mode, resolve; };
LINUX_ABI_END

// openat() of a path from a strict lookup. The lookup has resolved every link that may be followed, so a link the
// kernel meets now was put there since: openat2() refuses it, closing the gap between the check and the open.
static long open_resolved(bool cancelable, int dfd, const char* path, int linux_flags, unsigned int mode, bool beneath)
{
	struct linux_open_how how = {
		.flags = linux_flags,
		.mode = (linux_flags & LINUX_O_CREAT) ? (mode & 07777) : 0,
		// an absolute path is one the lookup could not keep on dfd (see vchroot_rebase_beneath)
		.resolve = LINUX_RESOLVE_NO_SYMLINKS | ((beneath && path[0] != '/') ? LINUX_RESOLVE_BENEATH : 0),
	};
	// openat() ignores the other flags of an O_PATH open, openat2() rejects them
	if (linux_flags & LINUX_O_PATH)
		how.flags &= LINUX_O_PATH | LINUX_O_DIRECTORY | LINUX_O_NOFOLLOW | LINUX_O_CLOEXEC;

	long ret;
	int tries = 0;
	do // EAGAIN: a rename or mount raced with a RESOLVE_BENEATH lookup
		ret = LINUX_SYSCALL_C(cancelable, __NR_openat2, dfd, path, &how, sizeof(how));
	while (ret == -LINUX_EAGAIN && ++tries < 8);
	// no openat2() (Linux before 5.6, or a seccomp filter): the lookup's answer stands, and only a final link put
	// there since is refused
	if (ret == -LINUX_ENOSYS || ret == -LINUX_EPERM)
		ret = LINUX_SYSCALL_C(cancelable, __NR_openat, dfd, path, linux_flags | LINUX_O_NOFOLLOW, mode);
	return ret;
}

// O_EXEC and O_SEARCH ask for execute (search) permission and nothing else, on a regular file or, with O_DIRECTORY,
// a directory (XNU's vn_authorize_open_existing). `pfd` is an O_PATH descriptor, which checks neither. Returns it,
// or a Linux error after closing it.
static int check_exec_only(int pfd, int flags)
{
	struct linux_stat st;
	int ret = host_file_stat(pfd, &st);
	if (ret == 0)
	{
		unsigned int fmt = st.st_mode & 0170000;
		if (fmt == 0120000 && !(flags & BSD_O_SYMLINK)) // S_IFLNK
			ret = -LINUX_ELOOP;
		else if (fmt == 0040000) // S_IFDIR
			ret = (flags & BSD_O_DIRECTORY) ? 0 : -LINUX_EISDIR;
		else if (fmt == 0140000) // S_IFSOCK
			ret = -LINUX_EOPNOTSUPP;
		else if (fmt != 0100000) // S_IFREG
			ret = -LINUX_EACCES;
	}
	if (ret == 0)
	{
		char path[32];
		__simple_sprintf(path, "/proc/self/fd/%d", pfd);
		ret = LINUX_SYSCALL(__NR_faccessat, LINUX_AT_FDCWD, path, LINUX_X_OK);
	}
	if (ret < 0)
	{
		LINUX_SYSCALL(__NR_close, pfd);
		return ret;
	}
	return pfd;
}

// O_EXLOCK and O_SHLOCK: open() takes the lock of flock(2), waiting for it unless O_NONBLOCK is given, and truncates only
// once it has it. O_EXLOCK wins if both are given. Test: darling/tests/open-lock.c
static long lock_opened(int fd, int flags, bool cancelable)
{
	int op = ((flags & BSD_O_EXLOCK) ? LINUX_LOCK_EX : LINUX_LOCK_SH) | ((flags & BSD_O_NONBLOCK) ? LINUX_LOCK_NB : 0);
	long ret = LINUX_SYSCALL_C(cancelable, __NR_flock, fd, op);
	if (ret == -LINUX_EBADF) // an O_PATH descriptor, i.e. a symbolic link itself (O_SYMLINK)
		ret = -LINUX_EOPNOTSUPP;
	if (ret == 0 && (flags & BSD_O_TRUNC))
	{
		ret = LINUX_SYSCALL(__NR_ftruncate, fd, 0);
		if (ret == -LINUX_EINVAL) // not open for writing (macOS truncates with O_RDONLY too) or not a regular file
		{
			char path[32];
			__simple_sprintf(path, "/proc/self/fd/%d", fd);
			ret = LINUX_SYSCALL(__NR_truncate, path, 0);
			if (ret == -LINUX_EINVAL) // not a regular file: O_TRUNC has no effect
				ret = 0;
		}
	}
	if (ret < 0)
	{
		LINUX_SYSCALL(__NR_close, fd);
		return errno_linux_to_bsd(ret);
	}
	return fd;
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
	}
	if (result < 0) {
		LINUX_SYSCALL(__NR_close, file);
		return result;
	}
	// Keep ordinary read-only opens working without a filesystem integrity backend.
	return file;
}

long sys_openat_common(int fd, const char* filename, int flags, unsigned int mode, bool cancelable)
{
	int ret, linux_flags;
	if (!filename)
		return -EFAULT;

	if ((flags & BSD_O_NOFOLLOW_ANY) && (flags & BSD_O_NOFOLLOW))
		return -EINVAL;
	// XNU takes O_EXEC (and so O_SEARCH) without an access mode only
	if ((flags & BSD_O_EXEC) && (flags & (BSD_O_WRONLY | BSD_O_RDWR)))
		return -EINVAL;
	// a file being created or truncated is opened as without O_EXEC
	if (flags & (BSD_O_CREAT | BSD_O_TRUNC))
	{
		if ((flags & BSD_O_EXEC) && (flags & BSD_O_CREAT) && (flags & BSD_O_DIRECTORY))
			return -EINVAL;
		flags &= ~BSD_O_EXEC;
	}

	linux_flags = oflags_bsd_to_linux(flags);
	// O_PATH first: the object's type and permission are checked before anything is opened for reading
	if (flags & BSD_O_EXEC)
		linux_flags |= LINUX_O_PATH;

	bool lock = flags & (BSD_O_EXLOCK | BSD_O_SHLOCK);
	if (lock)
		linux_flags &= ~LINUX_O_TRUNC;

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
	// (with O_RESOLVE_BENEATH the lookup below refuses it, as any absolute path)
	else if (strcmp(filename, "/dev/console") == 0 && !(flags & BSD_O_RESOLVE_BENEATH)) {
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
	if (flags & BSD_O_NOFOLLOW_ANY)
		vc.flags |= VCHROOT_NOFOLLOW_ANY;
	if (flags & BSD_O_RESOLVE_BENEATH)
		vc.flags |= VCHROOT_RESOLVE_BENEATH;
	vc.dfd = atfd(fd);

	// a strict open that meets a link the lookup did not see is looked up once more
	bool retried = false;
lookup:
	strcpy(vc.path, filename);
	ret = vchroot_expand(&vc);
	if (ret < 0) {
		if (ret == -LINUX_ENOTDIR)
		{
			long fork = rsrc_fork_open(atfd(fd), filename, flags, linux_flags);
			if (fork != RSRC_NOT_FORK)
				return fork;
		}
		return errno_vchroot_to_bsd(ret);
	}

	// /dev/bpfN has no Linux counterpart; it is emulated on packet sockets.
	int bpf_minor = bpf_device_minor(vc.path);
	if (bpf_minor >= 0)
		return bpf_device_open(bpf_minor, flags);

	// O_NOFOLLOW must refuse a symbolic link stored as an XSym file (FAT,
	// exFAT), which Linux sees as a regular file.
	if ((flags & BSD_O_NOFOLLOW) && !(flags & BSD_O_SYMLINK)
		&& (flags & (BSD_O_CREAT | BSD_O_EXCL)) != (BSD_O_CREAT | BSD_O_EXCL))
	{
		struct linux_stat st;
#ifdef __NR_newfstatat
		int st_ret = LINUX_SYSCALL(__NR_newfstatat, vc.dfd, vc.path, &st, LINUX_AT_SYMLINK_NOFOLLOW);
#else
		int st_ret = LINUX_SYSCALL(__NR_fstatat64, vc.dfd, vc.path, &st, LINUX_AT_SYMLINK_NOFOLLOW);
#endif
		if (st_ret == 0 && xsym_stat_fixup(vc.dfd, vc.path, &st))
			return errno_linux_to_bsd(-LINUX_ELOOP);
	}

	// when we're given O_SYMLINK, `oflags_bsd_to_linux` translates it into
	// O_NOFOLLOW and O_PATH
	// this is the only way to open the symlink itself on Linux
	// unfortunately, this presents additional challenges
	// only a select few Linux syscalls support O_PATH descriptors, which means
	// that for other syscalls, we either have to check for this and use an
	// `l` variant (e.g. `llistxattr` instead of `listxatrr`) or we're screwed

	if (vc.flags & VCHROOT_STRICT)
	{
		vchroot_rebase_beneath(&vc);
		ret = open_resolved(cancelable, vc.dfd, vc.path, linux_flags, mode, vc.flags & VCHROOT_RESOLVE_BENEATH);
		if (ret == -LINUX_ELOOP && !retried)
		{
			retried = true;
			goto lookup;
		}
	}
	else
		ret = LINUX_SYSCALL_C(cancelable, __NR_openat, vc.dfd, vc.path, linux_flags, mode);
	if (ret >= 0 && (flags & BSD_O_EXEC))
		ret = check_exec_only(ret, flags);
	if (ret == -LINUX_ENOTDIR)
	{
		long fork = rsrc_fork_open(atfd(fd), filename, flags, linux_flags);
		if (fork != RSRC_NOT_FORK)
			return fork;
	}
	if (ret < 0)
		// under O_RESOLVE_BENEATH, EXDEV is openat2() refusing to leave dfd
		ret = (flags & BSD_O_RESOLVE_BENEATH) ? errno_vchroot_to_bsd(ret) : errno_linux_to_bsd(ret);
	else if (linux_flags & LINUX_O_PATH)
		ret = reopen_non_symlink(ret, linux_flags);

	ret = nofile_limit_check_new(ret);
	if (lock && ret >= 0)
		ret = lock_opened(ret, flags, cancelable);
	return ret;
}
