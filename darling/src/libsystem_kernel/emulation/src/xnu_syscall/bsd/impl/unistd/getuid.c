#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getuid.h>

#include <stddef.h>
#include <libsimple/lock.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/conversion/errno.h>

#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

#include <darlingserver/rpc.h>

// the UID and GID related calls are called frequently, so making a server call for them each time is expensive.
// instead, since the server never changes our UID and GID on its own (we're always the ones that tell it to change it),
// we can just cache the UID and GID and only inform the server when we want to change them.

static libsimple_rwlock_t uidgid_rwlock = LIBSIMPLE_RWLOCK_INITIALIZER;
static int32_t stored_uid = -1;
static int32_t stored_gid = -1;

void __getuidgid(int32_t* uid, int32_t* gid) {
	int32_t tmp_uid = -1;
	int32_t tmp_gid = -1;

	libsimple_rwlock_lock_read(&uidgid_rwlock);
	tmp_uid = stored_uid;
	tmp_gid = stored_gid;
	libsimple_rwlock_unlock_read(&uidgid_rwlock);

	// if they're uninitialized, initialize them
	if (tmp_uid == -1 && tmp_gid == -1) {
		libsimple_rwlock_lock_write(&uidgid_rwlock);
		// check again if they're still uninitialized
		if (stored_uid == -1 && stored_gid == -1) {
			// fetch them from the server

			// NOTE: there's no possibility of deadlock here. the server needs the task lock to read/write
			//       the UID and GID, but the task lock is only held while in a server call (i.e. it doesn't
			//       remain locked after returning from a syscall). since the server doesn't even know about
			//       the `uidgid_rwlock` here, there's no chance of someone holding the task lock in the
			//       server while wanting the `uidgid_lock`.
			if (dserver_rpc_uidgid(-1, -1, &stored_uid, &stored_gid) < 0) {
				__simple_abort();
			}
		}
		tmp_uid = stored_uid;
		tmp_gid = stored_gid;
		libsimple_rwlock_unlock_write(&uidgid_rwlock);
	}

	if (uid) {
		*uid = tmp_uid;
	}
	if (gid) {
		*gid = tmp_gid;
	}
};

#define LINUX_X_OK 1
#define LINUX_AT_EACCESS 0x200
#define LINUX_CAPABILITY_VERSION_3 0x20080522
#define LINUX_CAP_DAC_BITS ((1u << 1) | (1u << 2)) // CAP_DAC_OVERRIDE, CAP_DAC_READ_SEARCH

// Makes the calling thread's effective DAC capabilities those of `wanted` that are permitted. Returns the bits it had,
// or -1 where they cannot be read. Best effort: on a failure nothing changes.
static int set_dac_capabilities(uint32_t wanted) {
#if !defined(__ppc__) && !defined(__ppc64__) // the emulator would hand the host PowerPC's byte order
	struct { uint32_t version; int pid; } header = { LINUX_CAPABILITY_VERSION_3, 0 };
	struct { uint32_t effective, permitted, inheritable; } data[2];

	if (LINUX_SYSCALL(__NR_capget, &header, data) != 0) {
		return -1;
	}
	const uint32_t held = data[0].effective & LINUX_CAP_DAC_BITS;
	const uint32_t effective = (data[0].effective & ~LINUX_CAP_DAC_BITS) | (wanted & data[0].permitted);
	if (effective != data[0].effective) {
		data[0].effective = effective;
		LINUX_SYSCALL(__NR_capset, &header, data);
	}
	return held;
#else
	return -1;
#endif
}

// Only guest user 0 may ignore file permissions. Linux goes by the effective capabilities of the calling thread, and the
// process stays user 0 of its namespace whatever the guest ids are.
void __apply_guest_uid(int32_t uid) {
	set_dac_capabilities(uid == 0 ? LINUX_CAP_DAC_BITS : 0);
}

// every exec of mldr starts with all capabilities, so user 0 has nothing to apply then
void __apply_inherited_guest_uid(void) {
	int32_t uid;
	__getuidgid(&uid, NULL);
	if (uid != 0) {
		__apply_guest_uid(uid);
	}
}

void __uidgid_postfork_child(void) {
	libsimple_rwlock_init(&uidgid_rwlock); // another thread may have held it at the fork
	// the child has the forking thread's capabilities, which may lag behind the process's ids either way
	int32_t uid;
	__getuidgid(&uid, NULL);
	__apply_guest_uid(uid);
}

// faccessat() with the effective capabilities, as file access itself is judged. Returns a Linux error.
long __access_as_guest(int dfd, const char* path, int mode) {
	long ret = LINUX_SYSCALL(__NR_faccessat2, dfd, path, mode, LINUX_AT_EACCESS);
	if (ret == -LINUX_ENOSYS || ret == -LINUX_EPERM) {
		ret = LINUX_SYSCALL(__NR_faccessat, dfd, path, mode);
	}
	return ret;
}

// openat() of something the emulation reads for itself, where macOS asks for execute (search) permission only.
long __open_for_emulation(int dfd, const char* path, int linux_flags) {
	long fd = LINUX_SYSCALL(__NR_openat, dfd, path, linux_flags, 0);
	if (fd != -LINUX_EACCES || __access_as_guest(dfd, path, LINUX_X_OK) != 0) {
		return fd;
	}
	// restore what the thread had: this copy's cached ids may be older than its capabilities (dyld has its own)
	const int held = set_dac_capabilities(LINUX_CAP_DAC_BITS);
	fd = LINUX_SYSCALL(__NR_openat, dfd, path, linux_flags, 0);
	if (held >= 0) {
		set_dac_capabilities(held);
	}
	return fd;
}

long __setuidgid(int32_t uid, int32_t gid) {
	int ret = 0;

	libsimple_rwlock_lock_write(&uidgid_rwlock);
	// see note about impossibility of deadlocks in __getuidgid
	ret = dserver_rpc_uidgid(uid, gid, NULL, NULL);
	if (ret == 0) {
		// only -1 means "unchanged"; other negative values are real ids (e.g. -2 is `nobody`)
		if (uid != -1) {
			stored_uid = uid;
			__apply_guest_uid(uid);
		}
		if (gid != -1) {
			stored_gid = gid;
		}
	} else {
		ret = errno_linux_to_bsd(ret);
	}
	libsimple_rwlock_unlock_write(&uidgid_rwlock);

	return ret;
};

long sys_getuid(void)
{
	int32_t uid;
	__getuidgid(&uid, NULL);
	// uid_t/gid_t are unsigned: return the value zero-extended, so that
	// ids such as -2 (nobody) are not taken for -errno.
	return (uint32_t) uid;
}
