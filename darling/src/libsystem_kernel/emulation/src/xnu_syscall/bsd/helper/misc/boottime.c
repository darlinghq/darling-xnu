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

// The boot time.
//
// XNU keeps the boot time as wall-clock time, so that the wall-clock time
// minus the boot time is the time since boot. When the wall clock is set,
// the kernel moves the boot time by the same amount, which keeps that
// difference (Darwin's CLOCK_MONOTONIC in Libc) continuous. The value is
// both kern.boottime and _COMM_PAGE_BOOTTIME_USEC, which Libc reads twice
// around gettimeofday() for every CLOCK_MONOTONIC read.
//
// The Linux equivalent is the btime of /proc/stat, which the host kernel
// moves the same way. Darling reports it in whole seconds, as before, so
// that every process sees the same value. mldr writes it into the commpage
// when a process starts. While the process runs, the commpage is brought up
// to date here when the host's wall clock was set: gettimeofday() checks once
// per new wall-clock second (a clock step also starts a new second) whether
// CLOCK_REALTIME - CLOCK_BOOTTIME is still within the second that the
// commpage holds, and only then reads /proc/stat again.

#include <darling/emulation/xnu_syscall/bsd/helper/misc/boottime.h>

#include <stdbool.h>
#include <stdint.h>
#include <sys/errno.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/common/string.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/linux_premigration/ext/sys/linux_time.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/readline.h>
#include "proc_boottime.h"

#define PRIVATE 1
#include <machine/cpu_capabilities.h>
#undef PRIVATE

// Linux clock IDs (Darwin's <time.h> numbers its clocks differently).
#define LINUX_CLOCK_REALTIME 0
#define LINUX_CLOCK_BOOTTIME 7

#define LINUX_PROT_READ 1
#define LINUX_PROT_WRITE 2

// Last known boot time in seconds; 0 until known.
static unsigned long boottime_cache;

static int read_proc_boottime(unsigned long* seconds)
{
	int fd = sys_open_nocancel("/proc/stat", BSD_O_RDONLY, 0);
	if (fd < 0)
		return fd;
	struct rdline_buffer buffer;
	_readline_init(&buffer);
	const char* line;
	*seconds = 0;
	while ((line = _readline(fd, &buffer)) != NULL)
	{
		if (strncmp(line, "btime ", 6) == 0)
		{
			if (!parse_proc_boottime(line + 6, seconds))
				*seconds = 0;
			break;
		}
	}
	close_internal(fd);
	return *seconds ? 0 : -EIO;
}

static int linux_clock(int clock, struct timespec* value)
{
	if (__darling_vdso_clock_gettime(clock, value) == 0)
		return 0;
	return LINUX_SYSCALL(__NR_clock_gettime, clock, value);
}

// The host kernel keeps btime as the whole seconds of the offset between
// CLOCK_REALTIME and CLOCK_BOOTTIME. While the current offset is still within
// the second that a btime describes, btime has not changed.
static bool boottime_cache_valid(unsigned long seconds)
{
	struct timespec boot, real;

	if (seconds == 0)
		return false;
	if (linux_clock(LINUX_CLOCK_BOOTTIME, &boot) < 0)
		return false;
	if (linux_clock(LINUX_CLOCK_REALTIME, &real) < 0)
		return false;

	long long offset_ns = (long long)(real.tv_sec - boot.tv_sec) * 1000000000LL
		+ (real.tv_nsec - boot.tv_nsec);
	long long cached_ns = (long long)seconds * 1000000000LL;

	return offset_ns >= cached_ns && offset_ns < cached_ns + 1000000000LL;
}

#ifdef _COMM_PAGE_BOOTTIME_USEC
static volatile uint64_t* commpage_boottime(void)
{
	return (volatile uint64_t*)(uintptr_t)_COMM_PAGE_BOOTTIME_USEC;
}

static int commpage_store_lock;

// The commpage is read-only to the guest; the kernel side opens it for the store.
static void commpage_store_boottime(unsigned long seconds)
{
	// A thread that finds another one storing leaves it to that one, which stores the same value.
	if (__atomic_exchange_n(&commpage_store_lock, 1, __ATOMIC_ACQUIRE))
		return;
	const uintptr_t page = (uintptr_t)_COMM_PAGE_START_ADDRESS;
	if (LINUX_SYSCALL(__NR_mprotect, page, 4096, LINUX_PROT_READ | LINUX_PROT_WRITE) == 0)
	{
		__atomic_store_n((uint64_t*)commpage_boottime(), (uint64_t)seconds * 1000000ULL, __ATOMIC_RELAXED);
		LINUX_SYSCALL(__NR_mprotect, page, 4096, LINUX_PROT_READ);
	}
	__atomic_store_n(&commpage_store_lock, 0, __ATOMIC_RELEASE);
}
#endif

int boottime_seconds(unsigned long* seconds)
{
	unsigned long value = __atomic_load_n(&boottime_cache, __ATOMIC_RELAXED);
#ifdef _COMM_PAGE_BOOTTIME_USEC
	// mldr put the boot time into the commpage: start from that.
	const uint64_t commpage_value = *commpage_boottime();
	if (value == 0)
		value = (unsigned long)(commpage_value / 1000000ULL);
#endif
	if (!boottime_cache_valid(value))
	{
		int err = read_proc_boottime(&value);
		if (err < 0)
			return err;
	}
	__atomic_store_n(&boottime_cache, value, __ATOMIC_RELAXED);
#ifdef _COMM_PAGE_BOOTTIME_USEC
	if (commpage_value != 0 && commpage_value != (uint64_t)value * 1000000ULL)
		commpage_store_boottime(value);
#endif
	*seconds = value;
	return 0;
}

// Wall-clock second of the last check.
static long boottime_checked_second;

void boottime_commpage_tick(long seconds)
{
#ifdef _COMM_PAGE_BOOTTIME_USEC
	if (__atomic_load_n(&boottime_checked_second, __ATOMIC_RELAXED) == seconds)
		return;
	__atomic_store_n(&boottime_checked_second, seconds, __ATOMIC_RELAXED);
	// A commpage without a boot time (the one of an older mldr) stays so:
	// Libc then asks kern.boottime itself.
	if (*commpage_boottime() == 0)
		return;
	unsigned long value;
	boottime_seconds(&value);
#else
	(void)seconds;
#endif
}
