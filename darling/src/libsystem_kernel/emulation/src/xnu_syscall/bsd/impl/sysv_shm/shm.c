/*
 * This file is part of Darling.
 *
 * Copyright (C) 2026 Lubos Dolezel
 *
 * System V shared memory on the host's own segments: shmget(2), shmat(2), shmdt(2)
 * and shmctl(2).
 */
#include <darling/emulation/xnu_syscall/bsd/impl/sysv_shm/shm.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/conversion/iovec.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

// <sys/ipc.h> and <sys/shm.h>: the values Darwin and Linux share
#define BSD_IPC_CREAT	01000
#define BSD_IPC_EXCL	02000
#define BSD_IPC_RMID	0
#define BSD_IPC_SET	1
#define BSD_IPC_STAT	2
#define BSD_SHM_RDONLY	010000
#define BSD_SHM_RND	020000

// Copies to or from the caller's buffer, giving EFAULT for a bad one instead of crashing
static long copy_user(int nr, void* local, void* user, unsigned long size)
{
	struct linux_iovec from = { (LINUX_PTR(void*)) local, size };
	struct linux_iovec to = { (LINUX_PTR(void*)) user, size };
	long ret = LINUX_SYSCALL(nr, LINUX_SYSCALL0(__NR_getpid), &from, 1, &to, 1, 0);

	if (ret < 0)
		return errno_linux_to_bsd(ret);
	return ret == (long) size ? 0 : -EFAULT;
}

long sys_shmget(int32_t key, unsigned long size, int shmflg)
{
	// other bits mean something else to Linux (IPC_NOWAIT is its SHM_HUGETLB)
	long ret = LINUX_SYSCALL(__NR_shmget, key, size, shmflg & (0777 | BSD_IPC_CREAT | BSD_IPC_EXCL));

	if (ret < 0)
		return errno_linux_to_bsd(ret);
	return ret;
}

long sys_shmat(int shmid, const void* shmaddr, int shmflg)
{
	// without Linux's SHM_REMAP and SHM_EXEC, which Darwin does not have
	long ret = LINUX_SYSCALL(__NR_shmat, shmid, shmaddr, shmflg & (BSD_SHM_RDONLY | BSD_SHM_RND));

	// an address in the upper half is negative too on 32-bit
	if ((unsigned long) ret >= (unsigned long) -4095)
		return errno_linux_to_bsd(ret);
	return ret;
}

long sys_shmdt(const void* shmaddr)
{
	long ret = LINUX_SYSCALL(__NR_shmdt, shmaddr);

	if (ret < 0)
		return errno_linux_to_bsd(ret);
	return 0;
}

long sys_shmctl(int shmid, int cmd, struct bsd_shmid_ds* buf)
{
	struct linux_shmid_ds linux_ds = {0};
	struct bsd_shmid_ds bsd_ds = {0};
	long ret;

	// IPC_RMID, IPC_SET and IPC_STAT have the same numbers on Linux
	if (cmd != BSD_IPC_RMID && cmd != BSD_IPC_SET && cmd != BSD_IPC_STAT)
		return -EINVAL;

	if (cmd == BSD_IPC_SET)
	{
		ret = copy_user(__NR_process_vm_readv, &bsd_ds, buf, sizeof(bsd_ds));
		if (ret)
			return ret;

		linux_ds.shm_perm.uid = bsd_ds.shm_perm.uid;
		linux_ds.shm_perm.gid = bsd_ds.shm_perm.gid;
		linux_ds.shm_perm.mode = bsd_ds.shm_perm.mode;
	}

	ret = LINUX_SYSCALL(__NR_shmctl, shmid, cmd, &linux_ds);
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	if (cmd != BSD_IPC_STAT)
		return 0;

	bsd_ds.shm_perm.uid = linux_ds.shm_perm.uid;
	bsd_ds.shm_perm.gid = linux_ds.shm_perm.gid;
	bsd_ds.shm_perm.cuid = linux_ds.shm_perm.cuid;
	bsd_ds.shm_perm.cgid = linux_ds.shm_perm.cgid;
	// Linux keeps flags of its own above the permission bits
	bsd_ds.shm_perm.mode = linux_ds.shm_perm.mode & 0777;
	bsd_ds.shm_perm._seq = linux_ds.shm_perm.seq;
	bsd_ds.shm_perm._key = linux_ds.shm_perm.key;
	bsd_ds.shm_segsz = linux_ds.shm_segsz;
	bsd_ds.shm_lpid = linux_ds.shm_lpid;
	bsd_ds.shm_cpid = linux_ds.shm_cpid;
	bsd_ds.shm_nattch = linux_ds.shm_nattch;
	bsd_ds.shm_atime = linux_ds.shm_atime;
	bsd_ds.shm_dtime = linux_ds.shm_dtime;
	bsd_ds.shm_ctime = linux_ds.shm_ctime;

	return copy_user(__NR_process_vm_writev, &bsd_ds, buf, sizeof(bsd_ds));
}
