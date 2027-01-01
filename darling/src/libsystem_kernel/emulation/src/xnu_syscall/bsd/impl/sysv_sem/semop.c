#include <darling/emulation/xnu_syscall/bsd/impl/sysv_sem/semop.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN
#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#include <darling/emulation/common/linux_abi.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/conversion/iovec.h>
#include <darling/emulation/conversion/sysv_sem/semctl.h>

extern void *malloc(__SIZE_TYPE__ size);
extern void free(void *ptr);

#define SEMOP_STACK_COUNT 64
#define SEMOP_FALLBACK_MAX 65536
#define LINUX_IPC_INFO 3

struct linux_sembuf
{
	uint16_t sem_num;
	int16_t sem_op;
	int16_t sem_flg;
};

_Static_assert(sizeof(struct linux_sembuf) == 6, "struct sembuf size");

static long copy_user_read(void *local, const void *user, unsigned long size)
{
	struct linux_iovec from = { (LINUX_PTR(void*)) local, size };
	struct linux_iovec to = { (LINUX_PTR(void*)) (void*) user, size };
	long ret = LINUX_SYSCALL(__NR_process_vm_readv, LINUX_SYSCALL0(__NR_getpid), &from, 1, &to, 1, 0);

	if (ret < 0)
		return errno_linux_to_bsd(ret);
	return ret == (long) size ? 0 : -EFAULT;
}
#endif

#define IPCOP_semop	1
#define IPCOP_semget	2
#define IPCOP_semctl	3

static int linux_semop_call(int semid, void *sops, int nsops)
{
#ifdef __NR_semop
	return LINUX_SYSCALL(__NR_semop, semid, sops, nsops);
#else
	return LINUX_SYSCALL(__NR_ipc, IPCOP_semop, semid, nsops, 0, sops);
#endif
}

long sys_semop(int semid, struct sembuf *sops, int nsops)
{
	int ret;

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN
	if (sops != NULL && nsops > 0 && semid >= 0)
	{
		unsigned long count = (unsigned long) nsops;
		if (count > SEMOP_STACK_COUNT)
		{
			struct linux_seminfo info = {0};
			int info_ret = LINUX_SYSCALL(__NR_semctl, 0, 0, LINUX_IPC_INFO, &info);
			unsigned long limit = (info_ret >= 0 && info.semopm > 0)
				? (unsigned long) info.semopm : SEMOP_FALLBACK_MAX;
			unsigned long max_count = (unsigned long) LONG_MAX / sizeof(struct linux_sembuf);

			if (limit > max_count)
				limit = max_count;
			if (count > limit)
			{
				ret = linux_semop_call(semid, sops, nsops);
				return ret < 0 ? errno_linux_to_bsd(ret) : 0;
			}
		}

		struct linux_sembuf stack_sops[SEMOP_STACK_COUNT];
		struct linux_sembuf *buf = stack_sops;
		if (count > SEMOP_STACK_COUNT)
		{
			buf = malloc(count * sizeof(struct linux_sembuf));
			if (buf == NULL)
				return -ENOMEM;
		}

		long err = copy_user_read(buf, sops, count * sizeof(struct linux_sembuf));
		if (err)
		{
			if (buf != stack_sops)
				free(buf);
			return err;
		}

		for (unsigned long i = 0; i < count; i++)
		{
			buf[i].sem_num = linux_le16(buf[i].sem_num);
			buf[i].sem_op = (int16_t) linux_le16((uint16_t) buf[i].sem_op);
			buf[i].sem_flg = (int16_t) linux_le16((uint16_t) buf[i].sem_flg);
		}

		ret = linux_semop_call(semid, buf, nsops);
		if (buf != stack_sops)
			free(buf);
		return ret < 0 ? errno_linux_to_bsd(ret) : 0;
	}
#endif

	ret = linux_semop_call(semid, sops, nsops);
	if (ret < 0)
		return errno_linux_to_bsd(ret);
	return 0;
}
