#include <darling/emulation/xnu_syscall/bsd/impl/sysv_sem/semctl.h>

#include <stdint.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/iovec.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN
#include <limits.h>
#include <stddef.h>

extern void *malloc(__SIZE_TYPE__ size);
extern void free(void *ptr);

#define GETALL 6
#define SETALL 9
#define LINUX_IPC_STAT 2
#define LINUX_SEM_INFO 19
#define LINUX_SEM_STAT_ANY 20
#define SEM_ARRAY_STACK_COUNT 64
#endif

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

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN
static long sem_set_nsems(int semid, int allow_stat_any, unsigned long *nsems_out)
{
	struct linux_semid_ds ds = {0};
	int ret = LINUX_SYSCALL(__NR_semctl, semid, 0, LINUX_IPC_STAT, &ds);

	if (ret == 0)
	{
		*nsems_out = ds.sem_nsems;
		return 0;
	}
	if (!allow_stat_any || ret != -LINUX_EACCES)
		return errno_linux_to_bsd(ret);

	int idx = semid & 0x7fff;
	if (LINUX_SYSCALL(__NR_semctl, idx, 0, LINUX_SEM_STAT_ANY, &ds) == semid)
	{
		*nsems_out = ds.sem_nsems;
		return 0;
	}

	struct linux_seminfo info = {0};
	int max_idx = LINUX_SYSCALL(__NR_semctl, 0, 0, LINUX_SEM_INFO, &info);
	for (int i = 0; i <= max_idx; i++)
	{
		if (LINUX_SYSCALL(__NR_semctl, i, 0, LINUX_SEM_STAT_ANY, &ds) == semid)
		{
			*nsems_out = ds.sem_nsems;
			return 0;
		}
	}

	return errno_linux_to_bsd(ret);
}
#endif

long sys_semctl(int semid, int semnum, int cmd, union xnu_semun arg)
{
	if (cmd < 0 || cmd >= sizeof(cmd_map) / sizeof(cmd_map[0]))
		return -EINVAL;

	int linux_cmd = cmd_map[cmd];
	struct linux_semid_ds linux_ds = {0};
	struct bsd_semid_ds bsd_ds = {0};
	// the whole union: val and array go to the kernel as they are
	void* linux_arg = arg.buf;

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN
	if (cmd == GETALL || cmd == SETALL)
	{
		unsigned long nsems = 0;
		long err = sem_set_nsems(semid, cmd == SETALL, &nsems);
		if (err)
			return err;

		if (nsems > 0)
		{
			if (nsems > (unsigned long) LONG_MAX / sizeof(unsigned short))
				return -ENOMEM;

			unsigned short stack_vals[SEM_ARRAY_STACK_COUNT];
			unsigned short *vals = stack_vals;
			if (nsems > SEM_ARRAY_STACK_COUNT)
			{
				vals = malloc(nsems * sizeof(unsigned short));
				if (vals == NULL)
					return -ENOMEM;
			}

			int ret;
			if (cmd == SETALL)
			{
				err = copy_user(__NR_process_vm_readv, vals, arg.array, nsems * sizeof(unsigned short));
				if (err)
				{
					if (vals != stack_vals)
						free(vals);
					return err;
				}
				for (unsigned long i = 0; i < nsems; i++)
					vals[i] = linux_le16(vals[i]);

				ret = LINUX_SYSCALL(__NR_semctl, semid, semnum, linux_cmd, vals);
				if (vals != stack_vals)
					free(vals);
				return ret < 0 ? errno_linux_to_bsd(ret) : ret;
			}

			ret = LINUX_SYSCALL(__NR_semctl, semid, semnum, linux_cmd, vals);
			if (ret < 0)
			{
				if (vals != stack_vals)
					free(vals);
				return errno_linux_to_bsd(ret);
			}
			for (unsigned long i = 0; i < nsems; i++)
				vals[i] = linux_le16(vals[i]);

			err = copy_user(__NR_process_vm_writev, vals, arg.array, nsems * sizeof(unsigned short));
			if (vals != stack_vals)
				free(vals);
			return err;
		}
	}
#endif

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
