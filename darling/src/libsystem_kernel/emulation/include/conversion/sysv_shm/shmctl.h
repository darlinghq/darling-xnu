#ifndef DARLING_CONVERSION_SYSV_SHM_SHMCTL
#define DARLING_CONVERSION_SYSV_SHM_SHMCTL

#include <darling/emulation/conversion/sysv_sem/semctl.h>

// The kernel's struct shmid64_ds. 32-bit x86 has the upper half of each time after it,
// 64-bit kernels have one long per time.
LINUX_ABI_BEGIN
struct linux_shmid_ds
{
	struct linux_ipc_perm shm_perm;
	unsigned long shm_segsz;
	long shm_atime;
#if !defined(__x86_64__) && !defined(__arm64__)
	unsigned long shm_atime_high;
#endif
	long shm_dtime;
#if !defined(__x86_64__) && !defined(__arm64__)
	unsigned long shm_dtime_high;
#endif
	long shm_ctime;
#if !defined(__x86_64__) && !defined(__arm64__)
	unsigned long shm_ctime_high;
#endif
	int32_t shm_cpid;
	int32_t shm_lpid;
	unsigned long shm_nattch;
	unsigned long unused[2];
};
LINUX_ABI_END

// struct __shmid_ds_new from <sys/shm.h>. The system call takes this one on every
// architecture: Libc converts the legacy structure itself.
#pragma pack(push, 4)
struct bsd_shmid_ds
{
	struct bsd_ipc_perm shm_perm;
	unsigned long shm_segsz;
	int32_t shm_lpid;
	int32_t shm_cpid;
	uint16_t shm_nattch;
	long shm_atime;
	long shm_dtime;
	long shm_ctime;
	void* shm_internal;
};
#pragma pack(pop)

#if defined(__x86_64__) || defined(__arm64__)
_Static_assert(sizeof(struct bsd_shmid_ds) == 76, "Darwin shmid_ds");
#else
_Static_assert(sizeof(struct linux_shmid_ds) == 84, "i386 shmid64_ds");
_Static_assert(sizeof(struct bsd_shmid_ds) == 56, "Darwin shmid_ds");
#endif
#if defined(__x86_64__)
_Static_assert(sizeof(struct linux_shmid_ds) == 112, "x86_64 shmid64_ds");
#endif

#endif // DARLING_CONVERSION_SYSV_SHM_SHMCTL
