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

// Which architecture of a universal binary a process is started with.
//
// posix_spawnattr_setbinpref_np() gives the architectures a spawn accepts, in the order of preference. The documented
// result (posix_spawnattr_setbinpref_np(3)): the first one the universal binary has is used; if it has none of them,
// the spawn fails with EBADARCH; CPU_TYPE_ANY at the end of the list falls back to the regular order instead. The
// choice of the slice is mldr's (it is given the list in __mldr_bprefs, see posix_spawn.c), but only the spawn can
// report the failure to its caller, so the spawn runs the check here before it replaces the process.
//
// Black-box observation of Mac OS X 10.14.4 and macOS 26.7.3 with a universal binary of i386 and x86_64 (tier 2):
// a list without a match gives EBADARCH from posix_spawn on both; a list that has CPU_TYPE_ANY behind the last
// unmatched entry starts the regular choice. A file that is not universal is not checked here: macOS 26 starts it
// whatever the list says, 10.14 refuses a mismatch, and Darling follows the more permissive one.
//
// The exec affinity is the documented way (Universal Binary Programming Guidelines, appendix on Rosetta, the
// sysctlbyname call "sysctl.proc_exec_affinity") to make the programs a process starts prefer one architecture of a
// universal binary, mostly the PowerPC half under Rosetta. Without a list of its own, a start in a process that has an
// affinity uses [affinity, CPU_TYPE_ANY]. A PowerPC process has the affinity PowerPC from its start: the programs it
// starts stay PowerPC when they have a PowerPC half (inference from Rosetta's behaviour, as the maintainer specified).

#include <darling/emulation/xnu_syscall/bsd/helper/misc/binpref.h>

#include <sys/errno.h>
#include <sys/fcntl.h>

#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/read.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>

#define FAT_MAGIC_BYTES    0xcafebabeu
#define FAT_MAGIC_64_BYTES 0xcafebabfu

// the file's own byte order is big endian, whatever the guest's is
static unsigned int be32(const unsigned char* p)
{
	return ((unsigned int) p[0] << 24) | ((unsigned int) p[1] << 16) | ((unsigned int) p[2] << 8) | p[3];
}

int binpref_check_header(const unsigned char* header, size_t length, const cpu_type_t prefs[BINPREF_COUNT])
{
	unsigned int magic, count, width;

	if (length < 8)
		return 0;

	magic = be32(header);
	if (magic == FAT_MAGIC_BYTES)
		width = 20;
	else if (magic == FAT_MAGIC_64_BYTES)
		width = 32;
	else
		return 0;

	count = be32(header + 4);
	// the table has to be inside what was read; a longer one is left to the loader to judge
	if (count > (length - 8) / width)
		return 0;

	for (int i = 0; i < BINPREF_COUNT; i++)
	{
		cpu_type_t pref = prefs[i];

		if (pref == 0)
			break;
		if (pref == CPU_TYPE_ANY)
			return 0;

		for (unsigned int j = 0; j < count; j++)
		{
			if ((cpu_type_t) be32(header + 8 + (size_t) j * width) == pref)
				return 0;
		}
	}

	return -EBADARCH;
}

int binpref_check_file(const char* path, const cpu_type_t prefs[BINPREF_COUNT])
{
	unsigned char header[BINPREF_HEADER_SIZE];
	int fd = sys_open_nocancel(path, BSD_O_RDONLY, 0);
	long got;

	if (fd < 0)
		return 0;
	got = sys_read_nocancel(fd, header, sizeof(header));
	close_internal(fd);
	if (got < 0)
		return 0;

	return binpref_check_header(header, (size_t) got, prefs);
}

#if defined(__ppc__)
// QUIRK: a PowerPC process starts with the exec affinity PowerPC, so that the universal programs it starts run their
// PowerPC half. Rosetta's behaviour (the processes it translates start their children PowerPC), stated in the task
// brief by the maintainer; inference tier, no black-box check is possible here. Test: ppc-fat-slice, "ppc parent".
static cpu_type_t exec_affinity = CPU_TYPE_POWERPC;
#else
static cpu_type_t exec_affinity = 0;
#endif

#if defined(__aarch64__)
// QUIRK: an ARM64 process starts the ARM64 half of a universal program. The program expects an Apple silicon Mac, where
// the system prefers that half (Apple, "About the Rosetta translation environment"). On an x86_64 host the loader's
// regular choice is the x86_64 half, which is right for the programs of the host's own architecture only. That a
// translated ARM64 process passes its architecture on is an inference from that article (tier 4). It is not the exec
// affinity: the process has not set one, and reads none. Test: darling/tests/spawn-same-arch.c.
#define REGULAR_CHOICE CPU_TYPE_ARM64
#else
#define REGULAR_CHOICE 0
#endif

cpu_type_t exec_affinity_get(void)
{
	return exec_affinity;
}

cpu_type_t exec_affinity_set(cpu_type_t type)
{
	cpu_type_t old = exec_affinity;

	exec_affinity = type;
	return old;
}

int exec_affinity_prefs(cpu_type_t prefs[BINPREF_COUNT])
{
	const cpu_type_t first = exec_affinity ? exec_affinity : REGULAR_CHOICE;

	if (first == 0)
		return 0;

	prefs[0] = first;
	prefs[1] = CPU_TYPE_ANY;
	prefs[2] = 0;
	prefs[3] = 0;
	return 1;
}
