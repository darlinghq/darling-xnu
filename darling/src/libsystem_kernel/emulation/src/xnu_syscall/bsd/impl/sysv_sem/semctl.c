#include <darling/emulation/xnu_syscall/bsd/impl/sysv_sem/semctl.h>

#include <stdint.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/iovec.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

#define IPC_SET 1
#define IPC_STAT 2

static const int cmd_map[] = { // bsd cmds to linux cmds
	0, 1, 2, 14, 11, 12, 13, 15, 16, 17
};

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

long sys_semctl(int semid, int semnum, int cmd, union xnu_semun arg)
{
	if (cmd < 0 || cmd >= sizeof(cmd_map) / sizeof(cmd_map[0]))
		return -EINVAL;

	int linux_cmd = cmd_map[cmd];
	struct linux_semid_ds linux_ds = {0};
	struct bsd_semid_ds bsd_ds = {0};
	// the whole union: val and array go to the kernel as they are
	void* linux_arg = arg.buf;

	if (cmd == IPC_SET)
	{
		long err = copy_user(__NR_process_vm_readv, &bsd_ds, arg.buf, sizeof(bsd_ds));
		if (err)
			return err;

		linux_ds.sem_perm.uid = bsd_ds.sem_perm.uid;
		linux_ds.sem_perm.gid = bsd_ds.sem_perm.gid;
		linux_ds.sem_perm.mode = bsd_ds.sem_perm.mode;
	}
	if (cmd == IPC_SET || cmd == IPC_STAT)
		linux_arg = &linux_ds;

	// no IPC_64: only ipc() takes it, semctl always uses the 64-bit structures
	int ret = LINUX_SYSCALL(__NR_semctl, semid, semnum, linux_cmd, linux_arg);

	if (ret < 0)
		return errno_linux_to_bsd(ret);

	if (cmd == IPC_STAT)
	{
		bsd_ds.sem_perm.uid = linux_ds.sem_perm.uid;
		bsd_ds.sem_perm.gid = linux_ds.sem_perm.gid;
		bsd_ds.sem_perm.cuid = linux_ds.sem_perm.cuid;
		bsd_ds.sem_perm.cgid = linux_ds.sem_perm.cgid;
		bsd_ds.sem_perm.mode = linux_ds.sem_perm.mode;
		bsd_ds.sem_perm._seq = linux_ds.sem_perm.seq;
		bsd_ds.sem_perm._key = linux_ds.sem_perm.key;
		bsd_ds.sem_nsems = linux_ds.sem_nsems;
		bsd_ds.sem_otime = linux_ds.sem_otime;
		bsd_ds.sem_ctime = linux_ds.sem_ctime;

		return copy_user(__NR_process_vm_writev, &bsd_ds, arg.buf, sizeof(bsd_ds));
	}

	// GETVAL, GETPID, GETNCNT and GETZCNT return their result
	return ret;
}
