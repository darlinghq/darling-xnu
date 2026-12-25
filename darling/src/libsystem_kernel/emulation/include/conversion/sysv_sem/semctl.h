#ifndef DARLING_CONVERSION_SYSV_SEM_SEMCTL
#define DARLING_CONVERSION_SYSV_SEM_SEMCTL


#include <darling/emulation/common/linux_abi.h>

#include <stddef.h>
#include <stdint.h>

union xnu_semun
{
	int val;
	struct bsd_semid_ds* buf;
	unsigned short* array;
};

// The kernel's struct ipc64_perm. i386 has a 16-bit mode followed by 16 bits of padding.
LINUX_ABI_BEGIN
struct linux_ipc_perm
{
	int32_t key;
	uint32_t uid;
	uint32_t gid;
	uint32_t cuid;
	uint32_t cgid;
	uint32_t mode;
	uint16_t seq;
	uint16_t pad;
	unsigned long unused[2];
};
LINUX_ABI_END

// The kernel's struct semid64_ds. Only arm64 uses the generic 64-bit one; x86_64 has a
// spare word after each time, where i386 has the upper half of the time.
LINUX_ABI_BEGIN
struct linux_semid_ds
{
	struct linux_ipc_perm sem_perm;
	long sem_otime;
#ifndef __arm64__
	unsigned long sem_otime_high;
#endif
	long sem_ctime;
#ifndef __arm64__
	unsigned long sem_ctime_high;
#endif
	unsigned long sem_nsems;
	unsigned long unused[2];
};
LINUX_ABI_END

// struct ipc_perm and struct __semid_ds_new from <sys/ipc.h> and <sys/sem.h>. The system call
// takes these on every architecture: Libc converts the legacy structure itself.
#pragma pack(push, 4)
struct bsd_ipc_perm
{
	uint32_t uid;
	uint32_t gid;
	uint32_t cuid;
	uint32_t cgid;
	uint16_t mode;
	uint16_t _seq;
	int32_t _key;
};

struct bsd_semid_ds
{
	struct bsd_ipc_perm sem_perm;
	int32_t sem_base;
	unsigned short sem_nsems;
	long sem_otime;
	int32_t sem_pad1;
	long sem_ctime;
	int32_t sem_pad2;
	int32_t sem_pad3[4];
};
#pragma pack(pop)

#if defined(__x86_64__)
_Static_assert(sizeof(struct linux_semid_ds) == 104, "x86_64 semid64_ds");
#elif defined(__arm64__)
_Static_assert(sizeof(struct linux_semid_ds) == 88, "arm64 semid64_ds");
#else
_Static_assert(sizeof(struct linux_semid_ds) == 64, "i386 semid64_ds");
#endif
_Static_assert(offsetof(struct linux_semid_ds, sem_otime) == (sizeof(long) == 8 ? 48 : 36), "ipc64_perm size");

// The kernel's struct seminfo (IPC_INFO and SEM_INFO).
LINUX_ABI_BEGIN
struct linux_seminfo
{
	int32_t semmap;
	int32_t semmni;
	int32_t semmns;
	int32_t semmnu;
	int32_t semmsl;
	int32_t semopm;
	int32_t semume;
	int32_t semusz;
	int32_t semvmx;
	int32_t semaem;
};
LINUX_ABI_END

_Static_assert(sizeof(struct linux_seminfo) == 40, "linux seminfo");
_Static_assert(sizeof(struct bsd_ipc_perm) == 24, "Darwin ipc_perm");
_Static_assert(sizeof(struct bsd_semid_ds) == (sizeof(long) == 8 ? 72 : 64), "Darwin semid_ds");
_Static_assert(offsetof(struct bsd_semid_ds, sem_otime) == 32, "Darwin sem_otime");

typedef union xnu_semun xnu_semun_t;

#endif // DARLING_CONVERSION_SYSV_SEM_SEMCTL
