#ifndef LINUX_SYSV_SHM_H
#define LINUX_SYSV_SHM_H

#include <stdint.h>

#include <darling/emulation/conversion/sysv_shm/shmctl.h>

long sys_shmget(int32_t key, unsigned long size, int shmflg);
long sys_shmat(int shmid, const void* shmaddr, int shmflg);
long sys_shmdt(const void* shmaddr);
long sys_shmctl(int shmid, int cmd, struct bsd_shmid_ds* buf);

#endif // LINUX_SYSV_SHM_H
