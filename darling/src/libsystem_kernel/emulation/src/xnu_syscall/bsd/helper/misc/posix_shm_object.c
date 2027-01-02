/**
 * This file is part of Darling.
 *
 * Copyright (C) 2027 Lubos Dolezel
 *
 * Darling is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Darling is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Darling.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <darling/emulation/xnu_syscall/bsd/helper/misc/posix_shm_object.h>

#include <mach/vm_page_size.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

#define LINUX_S_IFMT  0170000
#define LINUX_S_IFREG 0100000

// The device number of the host's /dev/shm, 0 if there is none.
static unsigned long long shm_device(void)
{
	static unsigned long long device;
	static int known;
	struct linux_stat lstat;
	int ret;

	if (__atomic_load_n(&known, __ATOMIC_ACQUIRE))
		return __atomic_load_n(&device, __ATOMIC_RELAXED);

#ifdef __NR_newfstatat
	ret = LINUX_SYSCALL(__NR_newfstatat, LINUX_AT_FDCWD, "/dev/shm", &lstat, 0);
#else
	ret = LINUX_SYSCALL(__NR_fstatat64, LINUX_AT_FDCWD, "/dev/shm", &lstat, 0);
#endif
	__atomic_store_n(&device, ret < 0 ? 0 : (unsigned long long) lstat.st_dev, __ATOMIC_RELAXED);
	__atomic_store_n(&known, 1, __ATOMIC_RELEASE);
	return ret < 0 ? 0 : (unsigned long long) lstat.st_dev;
}

int posix_shm_is_object(const struct linux_stat* lstat)
{
	return (lstat->st_mode & LINUX_S_IFMT) == LINUX_S_IFREG && (lstat->st_mode & POSIX_SHM_OBJECT_MARK)
		&& (unsigned long long) lstat->st_dev == shm_device();
}

long long posix_shm_round_length(long long length)
{
	long long mask = (vm_page_size ? (long long) vm_page_size : 4096) - 1;

	// a negative or overflowing length is for the host to refuse
	if (length < 0 || length > 0x7fffffffffffffffLL - mask)
		return length;
	return (length + mask) & ~mask;
}

void posix_shm_stat_fixup(struct linux_stat* lstat)
{
	struct linux_stat object;

	// QUIRK: fstat() of a shared memory object gives the permission bits without any file type, the owner and the
	// length in whole pages; every other field is 0. Not documented. Evidence: black-box observation on macOS 27.3
	// arm64 and 26.7.3 x86_64 (tier 2), and the published XNU source (bsd/kern/posix_shm.c, pshm_stat).
	// Test: posix-shm-fstat.
	__builtin_memset(&object, 0, sizeof(object));
	object.st_mode = lstat->st_mode & 0777;
	object.st_uid = lstat->st_uid;
	object.st_gid = lstat->st_gid;
	object.st_size = lstat->st_size;
	*lstat = object;
}
