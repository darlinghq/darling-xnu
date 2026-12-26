/**
 * This file is part of Darling.
 *
 * Copyright (C) 2026 Lubos Dolezel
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

// F_SETCONFINED marks the open file behind a descriptor as confined to the
// process: on Darwin such a file is not passed on by fork() and cannot be sent
// to another process (SCM_RIGHTS, fileports). The mark cannot be removed
// (F_SETCONFINED with 0 fails with EPERM), descriptors made by dup() share it,
// and F_GETCONFINED reports it.
//
// Here the mark is only recorded and reported; nothing is refused because of
// it. Darwin also requires the descriptor to have been opened with O_CLOFORK
// (else EBADF) and to be the only one for its open file (else EAGAIN). Linux
// has no close-on-fork flag and no reference count to check, so neither
// condition is checked: a confined file is still inherited and can be sent.
//
// The marks are kept in a small table of descriptor numbers, each with the
// device and inode of its file. A number can be closed behind this module's
// back and reused (by a forked child's guard table, or by a call that creates
// descriptors without telling it), so a mark only counts while the
// descriptor still refers to the same file. The table is lock free: it is
// copied by fork() in whatever state it is in.

#include <darling/emulation/xnu_syscall/bsd/helper/misc/fd_confined.h>

#include <stdbool.h>
#include <stdint.h>
#include <sys/errno.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

#define FD_CONFINED_MAX 128

enum {
	slot_free = 0,
	slot_writing = 1,
	slot_used = 2,
};

struct confined_slot {
	int state;
	int fd;
	uint64_t dev;
	uint64_t ino;
};

static struct confined_slot confined_slots[FD_CONFINED_MAX];
static int confined_count;

static long host_identity(int fd, uint64_t* dev, uint64_t* ino)
{
	struct linux_stat st;
	long ret;

#ifdef __NR_fstat64
	ret = LINUX_SYSCALL(__NR_fstat64, fd, &st);
#else
	ret = LINUX_SYSCALL(__NR_fstat, fd, &st);
#endif
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	*dev = st.st_dev;
	*ino = st.st_ino;
	return 0;
}

static void release_slot(struct confined_slot* slot)
{
	int expected = slot_used;
	if (__atomic_compare_exchange_n(&slot->state, &expected, slot_free, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
		__atomic_fetch_sub(&confined_count, 1, __ATOMIC_RELAXED);
}

// The slot that marks fd, or NULL.
static struct confined_slot* find_slot(int fd)
{
	if (__atomic_load_n(&confined_count, __ATOMIC_RELAXED) == 0)
		return 0;

	for (int i = 0; i < FD_CONFINED_MAX; i++) {
		struct confined_slot* slot = &confined_slots[i];
		if (__atomic_load_n(&slot->state, __ATOMIC_ACQUIRE) == slot_used && slot->fd == fd)
			return slot;
	}
	return 0;
}

// Whether fd is marked and still refers to the file it was marked for. A mark
// left behind by an earlier owner of the number is dropped.
static int is_confined(int fd, uint64_t dev, uint64_t ino)
{
	struct confined_slot* slot = find_slot(fd);
	if (!slot)
		return 0;
	if (slot->dev == dev && slot->ino == ino)
		return 1;
	release_slot(slot);
	return 0;
}

static void mark(int fd, uint64_t dev, uint64_t ino)
{
	if (is_confined(fd, dev, ino))
		return;

	for (int i = 0; i < FD_CONFINED_MAX; i++) {
		struct confined_slot* slot = &confined_slots[i];
		int expected = slot_free;
		if (!__atomic_compare_exchange_n(&slot->state, &expected, slot_writing, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
			continue;
		slot->fd = fd;
		slot->dev = dev;
		slot->ino = ino;
		__atomic_fetch_add(&confined_count, 1, __ATOMIC_RELAXED);
		__atomic_store_n(&slot->state, slot_used, __ATOMIC_RELEASE);
		return;
	}
	// The table is full: the call still succeeds, F_GETCONFINED reports 0.
}

long fd_confined_set(int fd, long arg)
{
	uint64_t dev, ino;
	long ret = host_identity(fd, &dev, &ino);
	if (ret < 0)
		return ret;

	// The mark is permanent.
	if (arg == 0)
		return -EPERM;

	mark(fd, dev, ino);
	return 0;
}

long fd_confined_get(int fd)
{
	uint64_t dev, ino;
	long ret = host_identity(fd, &dev, &ino);
	if (ret < 0)
		return ret;
	return is_confined(fd, dev, ino);
}

void fd_confined_close(int fd)
{
	struct confined_slot* slot = find_slot(fd);
	if (slot)
		release_slot(slot);
}

void fd_confined_dup(int oldfd, int newfd)
{
	uint64_t dev, ino;

	if (oldfd == newfd)
		return;

	fd_confined_close(newfd);
	if (__atomic_load_n(&confined_count, __ATOMIC_RELAXED) == 0)
		return;
	if (host_identity(oldfd, &dev, &ino) < 0)
		return;
	if (is_confined(oldfd, dev, ino))
		mark(newfd, dev, ino);
}
