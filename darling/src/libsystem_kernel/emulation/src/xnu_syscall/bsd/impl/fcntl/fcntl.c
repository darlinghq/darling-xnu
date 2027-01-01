#include <darling/emulation/xnu_syscall/bsd/helper/xattr/rsrc_fork.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/fcntl.h>
#include <darling/emulation/common/dc_image_snapshot.h>

#include <sys/errno.h>
#include <sys/fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>

#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/conversion/fcntl/fcntl.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bsdthread/cancelable.h>
#include <darling/emulation/xnu_syscall/mach/impl/mach_time.h>
#include <darling/emulation/linux_premigration/ext/darling-nanosleep.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/fdpath.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/nofile_limit.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bpf/bpf_device.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/fd_confined.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/nosigpipe.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/route_socket.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/fstore_passthrough.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/protection_class.h>
#include <darling/emulation/xnu_syscall/bsd/impl/misc/csops.h>
#include <darling/emulation/xnu_syscall/bsd/impl/stat/fstat.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/pread.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/write.h>

#include <darlingserver/rpc.h>

#ifndef O_NOFOLLOW
#   define O_NOFOLLOW 0x0100
#endif
#ifndef O_DIRECTORY
#   define O_DIRECTORY 0x100000
#endif
#ifndef MAXPATHLEN
#	define MAXPATHLEN 1024
#endif

extern int sprintf(char *str, const char *format, ...);
long sys_readlink(const char* path, char* buf, unsigned long bsize);

extern void kqueue_dup(int oldfd, int newfd);

static short int flock_type_linux_to_bsd(short int linux) {
	switch (linux) {
		case LINUX_F_RDLCK: return F_RDLCK;
		case LINUX_F_WRLCK: return F_WRLCK;
		case LINUX_F_UNLCK: return F_UNLCK;
		default:            return -1;
	};
};

static short int flock_type_bsd_to_linux(short int bsd) {
	switch (bsd) {
		case F_RDLCK: return LINUX_F_RDLCK;
		case F_WRLCK: return LINUX_F_WRLCK;
		case F_UNLCK: return LINUX_F_UNLCK;
		default:      return -1;
	};
};

static int cmd_bsd_to_linux(int bsd) {
	switch (bsd) {
		case F_DUPFD:  return LINUX_F_DUPFD;
		case F_GETFD:  return LINUX_F_GETFD;
		case F_SETFD:  return LINUX_F_SETFD;
		case F_GETFL:  return LINUX_F_GETFL;
		case F_SETFL:  return LINUX_F_SETFL;
		case F_GETOWN: return LINUX_F_GETOWN;
		case F_SETOWN: return LINUX_F_SETOWN;
		case F_SETLK:  return LINUX_F_SETLK;
		case F_SETLKW: return LINUX_F_SETLKW;
		case F_GETLK:  return LINUX_F_GETLK;
		case F_OFD_SETLK:  return LINUX_F_OFD_SETLK;
		case F_OFD_SETLKW: return LINUX_F_OFD_SETLKW;
		// Linux reports no owner pid for an OFD lock that conflicts, so the owner pid that
		// F_OFD_GETLKPID matches on is not available: it reports like F_OFD_GETLK.
		case F_OFD_GETLK:
		case F_OFD_GETLKPID: return LINUX_F_OFD_GETLK;
		case F_DUPFD_CLOEXEC: return LINUX_F_DUPFD_CLOEXEC;
		default:       return -1;
	};
};

// F_ADDFILESIGS, F_ADDFILESIGS_RETURN: darlingserver reads the signature of
// the Mach-O image at `fs_file_start` itself. Only a policy that enforces
// code signing refuses an image whose signature is not valid; otherwise
// nothing is refused, and an image without a valid signature covers nothing.
static long add_file_signatures(int fd, int cmd, fsignatures_t* signatures)
{
	uint32_t status = 0, flags = 0, page_size_log2 = 0;
	uint64_t code_limit = 0;
	bool library_validation_ok = false;
	off_t end = 0;
	int ret;

	if (signatures == NULL)
		return -EFAULT;

	ret = dserver_rpc_cs_verify_image(fd, (uint64_t)signatures->fs_file_start,
		&status, &flags, &code_limit, &page_size_log2, &library_validation_ok);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	if (status == dserver_cs_status_valid) {
		// the signed range ends at the code limit, rounded up to a hash page
		uint64_t page_mask = (page_size_log2 > 0 && page_size_log2 < 32) ? (1ull << page_size_log2) - 1 : 0;
		end = (off_t)((code_limit + page_mask) & ~page_mask);
	} else {
		// A dyld cache is a signed file but has no Mach-O load commands.
		if (status == dserver_cs_status_invalid && signatures->fs_file_start == 0 &&
				signatures->fs_blob_start != NULL && signatures->fs_blob_size != 0) {
			uint64_t offset = (uintptr_t)signatures->fs_blob_start;
			ret = errno_linux_to_bsd(dserver_rpc_cs_verify_dyld_cache(fd, offset, signatures->fs_blob_size));
			if (ret == 0)
				end = (off_t)offset;
			else if (ret != -ENOEXEC)
				return ret;
		}
		if (end == 0 && cs_own_policy() == dserver_code_signing_policy_enforce)
			return -EBADEXEC;
	}

	if (cmd == F_ADDFILESIGS_RETURN)
		signatures->fs_file_start = end;

	return 0;
}

static long add_simulator_loader_signature(int fd, fsignatures_t* signatures)
{
	uint64_t signed_end = 0;
	int ret;

	if (signatures == NULL)
		return -EFAULT;
	if (signatures->fs_file_start < 0)
		return -EINVAL;

	ret = dserver_rpc_cs_verify_simulator_loader(fd, (uint64_t)signatures->fs_file_start,
		(uintptr_t)signatures->fs_blob_start, signatures->fs_blob_size, &signed_end);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	signatures->fs_file_start = (off_t)signed_end;
	return 0;
}

// F_CHECK_LV: whether the calling process's library validation accepts the
// image. Library validation refuses nothing unless the policy enforces code
// signing, so only then is darlingserver asked.
static long check_library_validation(int fd, fchecklv_t* check)
{
	static const char message[] = "library validation refused the image: it is neither a platform binary nor signed by the same team";
	uint32_t status = 0, flags = 0, page_size_log2 = 0;
	uint64_t code_limit = 0;
	bool library_validation_ok = false;
	int ret;

	if (check == NULL)
		return -EFAULT;
	if (cs_own_policy() != dserver_code_signing_policy_enforce)
		return 0;

	ret = dserver_rpc_cs_verify_image(fd, (uint64_t)check->lv_file_start,
		&status, &flags, &code_limit, &page_size_log2, &library_validation_ok);
	if (ret < 0)
		return errno_linux_to_bsd(ret);
	if (library_validation_ok)
		return 0;

	if (check->lv_error_message != NULL && check->lv_error_message_size > 0) {
		size_t length = sizeof(message) - 1;
		if (length >= check->lv_error_message_size)
			length = check->lv_error_message_size - 1;
		memcpy(check->lv_error_message, message, length);
		((char*)check->lv_error_message)[length] = '\0';
	}
	return -EPERM;
}

// QUIRK: F_GETPROTECTIONCLASS and F_SETPROTECTIONCLASS. Linux files have
// no data protection class, so report what macOS reports for a file whose
// class was never set: class C (3) for a regular file
// and 0 for a directory; ENOTSUP for a device and EBADF for a descriptor
// that is not a vnode (pipe, socket). F_SETPROTECTIONCLASS accepts classes
// 1 to 4 and fails with EPERM for 6 and 7 and EINVAL for anything else;
// the class is not stored. Not documented. Evidence: black-box observation
// on macOS 27.0.1, arm64 and x86_64 under Rosetta (tier 2). Test:
// the protection class checks in syscall-small-fixes.c (guest test).
static long protection_class(int fd, int cmd, int pclass)
{
	darling_stat64_t st;
	long ret;

	ret = sys_fstat64(fd, &st);
	if (ret < 0)
		return ret;

	switch (st.st_mode & S_IFMT)
	{
		case S_IFREG:
		case S_IFDIR:
			break;
		case S_IFCHR:
		case S_IFBLK:
			return -ENOTSUP;
		default:
			return -EBADF;
	}

	if (cmd == F_GETPROTECTIONCLASS)
		return darling_protection_class_of_mode(st.st_mode);

	if (pclass >= 1 && pclass <= 4)
		return 0;
	if (pclass == 6 || pclass == 7)
		return -EPERM;
	return -EINVAL;
}

// DC_F_SNAPSHOT_IMAGE (see dc_image_snapshot.h)
static long snapshot_image(int fd)
{
	static const char name[] = "darling-image-snapshot";
	char buffer[16384];
	// sys_fstat fills the legacy (32-bit inode) layout of the fstat system call,
	// which is not the struct stat this file is compiled with; stat64 is unambiguous
	darling_stat64_t st;
	long snapshot, ret;
	unsigned long long offset = 0;

	ret = sys_fstat64(fd, &st);
	if (ret < 0)
		return ret;
	if ((st.st_mode & S_IFMT) != S_IFREG || st.st_size <= 0)
		return -EINVAL;
	if ((unsigned long long)st.st_size > DC_SNAPSHOT_IMAGE_MAX)
		return -EFBIG;

	snapshot = LINUX_SYSCALL(__NR_memfd_create, name, LINUX_MFD_CLOEXEC | LINUX_MFD_ALLOW_SEALING);
	if (snapshot < 0)
		return errno_linux_to_bsd(snapshot);
	snapshot = nofile_limit_check_new(snapshot);
	if (snapshot < 0)
		return snapshot;

	while (offset < (unsigned long long)st.st_size) {
		unsigned long long left = (unsigned long long)st.st_size - offset;
		long got, written = 0;

		got = sys_pread_nocancel(fd, buffer, left < sizeof(buffer) ? (int)left : (int)sizeof(buffer), (long long)offset);
		if (got == -EINTR)
			continue;
		if (got <= 0) {
			// the file became shorter while it was copied
			ret = (got < 0) ? got : -EIO;
			goto fail;
		}

		while (written < got) {
			long put = sys_write_nocancel(snapshot, buffer + written, (int)(got - written));
			if (put == -EINTR)
				continue;
			if (put <= 0) {
				ret = (put < 0) ? put : -EIO;
				goto fail;
			}
			written += put;
		}

		offset += (unsigned long long)got;
	}

#ifdef __NR_fcntl64
	ret = LINUX_SYSCALL(__NR_fcntl64, snapshot, LINUX_F_ADD_SEALS,
#else
	ret = LINUX_SYSCALL(__NR_fcntl, snapshot, LINUX_F_ADD_SEALS,
#endif
		LINUX_F_SEAL_SEAL | LINUX_F_SEAL_SHRINK | LINUX_F_SEAL_GROW | LINUX_F_SEAL_WRITE);
	if (ret < 0) {
		ret = errno_linux_to_bsd(ret);
		goto fail;
	}

	return snapshot;

fail:
	sys_close_nocancel(snapshot);
	return ret;
}

static long sys_fcntl_common(int fd, int cmd, long arg, bool cancelable);

_Static_assert(sizeof(struct linux_flock64) == (sizeof(long) == 8 ? 32 : 24), "struct flock64 layout");

static void flock_bsd_to_linux(struct linux_flock* linux_struct, const struct bsd_flock* bsd_struct) {
	linux_struct->l_type = flock_type_bsd_to_linux(bsd_struct->l_type);
	linux_struct->l_whence = bsd_struct->l_whence;
	linux_struct->l_start = bsd_struct->l_start;
	linux_struct->l_len = bsd_struct->l_len;
	linux_struct->l_pid = bsd_struct->l_pid;
}

// Linux requires l_pid to be 0 on input for the OFD commands (fcntl(2)).
static void flock_bsd_to_linux64(struct linux_flock64* linux_struct, const struct bsd_flock* bsd_struct) {
	linux_struct->l_type = flock_type_bsd_to_linux(bsd_struct->l_type);
	linux_struct->l_whence = bsd_struct->l_whence;
	linux_struct->l_start = bsd_struct->l_start;
	linux_struct->l_len = bsd_struct->l_len;
	linux_struct->l_pid = 0;
}

static void flock_linux64_to_bsd(struct bsd_flock* bsd_struct, const struct linux_flock64* linux_struct) {
	bsd_struct->l_type = flock_type_linux_to_bsd(linux_struct->l_type);
	bsd_struct->l_whence = linux_struct->l_whence;
	bsd_struct->l_start = linux_struct->l_start;
	bsd_struct->l_len = linux_struct->l_len;
	bsd_struct->l_pid = linux_struct->l_pid;
}

// F_SETLKWTIMEOUT, F_OFD_SETLKWTIMEOUT: Linux has no timed lock, so poll the non-waiting
// form every millisecond until the timeout runs out. xnu waits with msleep() and
// lf_setlock() turns its EWOULDBLOCK into ETIMEDOUT (kern_lockf.c:818-821). msleep() computes
// the timeout as tv_sec * NSEC_PER_SEC + tv_nsec in uint64 with no range check, and a
// total of 0 means no deadline (kern_synch.c:362-363). A zero total, or one too large to add to
// the clock, waits like F_SETLKW.
static long sys_fcntl_lock_timeout(int fd, int cmd, struct bsd_flocktimeout* bsd_struct, bool cancelable)
{
	bool ofd = cmd == F_OFD_SETLKWTIMEOUT;
	long ret;
	uint64_t timeout_ns = (uint64_t)bsd_struct->tv_sec * 1000000000ull + (uint64_t)bsd_struct->tv_nsec;

	if (timeout_ns == 0 || timeout_ns > UINT64_MAX / 2)
		return sys_fcntl_common(fd, ofd ? F_OFD_SETLKW : F_SETLKW, (long) &bsd_struct->fl, cancelable);

	struct linux_flock posix_lock;
	struct linux_flock64 ofd_lock;
	void* lock;
	if (ofd) {
		flock_bsd_to_linux64(&ofd_lock, &bsd_struct->fl);
		lock = &ofd_lock;
	} else {
		flock_bsd_to_linux(&posix_lock, &bsd_struct->fl);
		lock = &posix_lock;
	}

	uint64_t deadline_ns = darling_monotonic_ns() + timeout_ns;

	for (;;)
	{
#ifdef __NR_fcntl64
		ret = LINUX_SYSCALL(__NR_fcntl64, fd, ofd ? LINUX_F_OFD_SETLK : LINUX_F_SETLK, lock);
#else
		ret = LINUX_SYSCALL(__NR_fcntl, fd, ofd ? LINUX_F_OFD_SETLK : LINUX_F_SETLK, lock);
#endif
		if (ret != -LINUX_EAGAIN && ret != -LINUX_EACCES)
			return errno_linux_to_bsd(ret);

		uint64_t now_ns = darling_monotonic_ns();
		if (now_ns >= deadline_ns)
			return -ETIMEDOUT;

		uint64_t step_ns = deadline_ns - now_ns;
		if (step_ns > 1000000)
			step_ns = 1000000;
		// EINTR only when a guest signal handler ran or a cancel is pending
		ret = __darling_nanosleep(cancelable, 0, (int32_t)step_ns);
		if (ret != 0)
			return -ret;
	}
}

long sys_fcntl(int fd, int cmd, long arg)
{
	CANCELATION_POINT();
	return sys_fcntl_common(fd, cmd, arg, true);
}

long sys_fcntl_nocancel(int fd, int cmd, long arg)
{
	return sys_fcntl_common(fd, cmd, arg, false);
}

static long sys_fcntl_common(int fd, int cmd, long arg, bool cancelable)
{
	int ret, linux_cmd = cmd_bsd_to_linux(cmd);
	long original_arg = arg;

	switch (cmd)
	{
		case F_ADDFILESIGS:
		case F_ADDFILESIGS_RETURN:
			return add_file_signatures(fd, cmd, (fsignatures_t*)arg);
		case F_ADDFILESIGS_FOR_DYLD_SIM:
			return add_simulator_loader_signature(fd, (fsignatures_t*)arg);
		case F_CHECK_LV:
			return check_library_validation(fd, (fchecklv_t*)arg);
		case DC_F_SNAPSHOT_IMAGE:
			return snapshot_image(fd);
		case F_SETFD:
			// Only FD_CLOEXEC is kept. macOS 26.7.3 accepts other bits too (FD_CLOFORK, unknown ones)
			// without an error, but F_GETFD does not report them afterwards and F_SETCONFINED still finds
			// the descriptor not close-on-fork after FD_CLOFORK (black-box observation; test:
			// fcntl-confined.c).
			arg &= FD_CLOEXEC;
			break;
		case F_SETFL:
			arg = setfl_bsd_to_linux(arg);
			break;
		case F_DUPFD:
		case F_DUPFD_CLOEXEC:
			// fcntl(2): EINVAL for a minimum beyond the descriptor limit
			if (arg >= 0 && arg <= INT_MAX && nofile_limit_exceeded((int)arg))
				return -EINVAL;
			break;
		// Darling has no firmlinks, so the path without them is the same; Example (#bybylang): GETPATH | GETPATH_NOFIRMLINK => path(fd)
		case F_GETPATH_NOFIRMLINK:
		case F_GETPATH:
		{
			long fork_result;

			if (rsrc_fork_count && rsrc_fork_getpath(fd, arg, MAXPATHLEN, &fork_result))
				return fork_result < 0 ? errno_linux_to_bsd(fork_result) : 0;

			ret = fdpath(fd, arg, MAXPATHLEN);

			// /proc has no entry for a descriptor that is not open, for which fcntl(2) gives EBADF; Example (#bybylang): if ret == ENOENT and not is_open(fd) { ret = EBADF }
			if (ret == -LINUX_ENOENT && LINUX_SYSCALL(__NR_fcntl, fd, LINUX_F_GETFD, 0) == -LINUX_EBADF)
				ret = -LINUX_EBADF;
			if (ret < 0)
				return errno_linux_to_bsd(ret);

			return 0;
		}
		case F_SETLKWTIMEOUT:
		case F_OFD_SETLKWTIMEOUT:
			return sys_fcntl_lock_timeout(fd, cmd, (struct bsd_flocktimeout*)arg, cancelable);
		case F_SETLK:
		case F_SETLKW:
		case F_GETLK: {
			struct bsd_flock* bsd_struct = arg;
			struct linux_flock* linux_struct = __builtin_alloca(sizeof(struct linux_flock));
			flock_bsd_to_linux(linux_struct, bsd_struct);
			arg = linux_struct;
		} break;
		case F_OFD_SETLK:
		case F_OFD_SETLKW:
		case F_OFD_GETLK:
		case F_OFD_GETLKPID: {
			struct linux_flock64* linux_struct = __builtin_alloca(sizeof(struct linux_flock64));
			flock_bsd_to_linux64(linux_struct, (struct bsd_flock*)arg);
			arg = linux_struct;
		} break;
		case F_PREALLOCATE:
		case F_PUNCHHOLE:
		case F_RDADVISE:
		case F_RDAHEAD:
		case F_FULLFSYNC:
			if (rsrc_fork_count && rsrc_fork_is(fd))
				return rsrc_fork_sync(fd);
			// fall through
		case F_BARRIERFSYNC:
		case F_LOG2PHYS:
		case F_LOG2PHYS_EXT:
			// Storage-control commands whose contract has a Linux host
			// analogue. The helper returns the Darwin errno directly.
			return darling_fstore_passthrough(fd, (unsigned long) cmd, (void*) arg);
		case F_NOCACHE:
		{
			// Only a caching hint; Linux has no per-descriptor equivalent
			// (O_DIRECT has alignment requirements that F_NOCACHE does
			// not), so accept it on any valid descriptor.
#ifdef __NR_fcntl64
			ret = LINUX_SYSCALL(__NR_fcntl64, fd, LINUX_F_GETFD, 0);
#else
			ret = LINUX_SYSCALL(__NR_fcntl, fd, LINUX_F_GETFD, 0);
#endif
			if (ret < 0)
				return errno_linux_to_bsd(ret);
			return 0;
		}
		case F_GETPROTECTIONCLASS:
		case F_SETPROTECTIONCLASS:
			return protection_class(fd, cmd, (int) arg);
		// F_SINGLE_WRITER: a hint that one process writes the file; there is nothing to do for it here.
		case F_SINGLE_WRITER:
			return 0;
		case F_SETNOSIGPIPE:
		case F_GETNOSIGPIPE:
			// The descriptor has to exist, as on Darwin.
			ret = LINUX_SYSCALL(__NR_fcntl, fd, LINUX_F_GETFD, 0);
			if (ret < 0)
				return errno_linux_to_bsd(ret);
			if (cmd == F_GETNOSIGPIPE)
				return nosigpipe_get(fd);
			return nosigpipe_set(fd, arg != 0);
		case F_SETCONFINED:
			return fd_confined_set(fd, arg);
		case F_GETCONFINED:
			return fd_confined_get(fd);
		// TODO: implement remaining commands
		default:
			if (linux_cmd == -1)
				return -EINVAL;
	}

#ifdef __NR_fcntl64
	ret = LINUX_SYSCALL_C(cancelable && (cmd == F_SETLKW || cmd == F_OFD_SETLKW), __NR_fcntl64, fd, linux_cmd, arg);
#else
	ret = LINUX_SYSCALL_C(cancelable && (cmd == F_SETLKW || cmd == F_OFD_SETLKW), __NR_fcntl, fd, linux_cmd, arg);
#endif
	if (ret < 0)
	{
		ret = errno_linux_to_bsd(ret);
		return ret;
	}

	switch (cmd)
	{
		case F_GETFL:
			ret = oflags_linux_to_bsd(ret);
			break;
		case F_SETLK:
		case F_SETLKW:
		case F_GETLK: {
			struct bsd_flock* bsd_struct = original_arg;
			struct linux_flock* linux_struct = arg;
			bsd_struct->l_type = flock_type_linux_to_bsd(linux_struct->l_type);
			bsd_struct->l_whence = linux_struct->l_whence;
			bsd_struct->l_start = linux_struct->l_start;
			bsd_struct->l_len = linux_struct->l_len;
			bsd_struct->l_pid = linux_struct->l_pid;
		} break;
		case F_OFD_SETLK:
		case F_OFD_SETLKW:
		case F_OFD_GETLK:
		case F_OFD_GETLKPID:
			flock_linux64_to_bsd((struct bsd_flock*)original_arg, (struct linux_flock64*)arg);
			break;
		case F_DUPFD:
		case F_DUPFD_CLOEXEC:
			ret = nofile_limit_check_new(ret);
			if (ret >= 0) {
				kqueue_dup(fd, ret);
				bpf_device_dup(fd, ret);
				nosigpipe_dup(fd, ret);
				route_socket_dup(fd, ret);
				fd_confined_dup(fd, ret);
				if (rsrc_fork_count)
					rsrc_fork_dup(fd, ret);
			}
			break;
	}

	return ret;
}
