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

// Host test: the region path flavors of proc_pidinfo() answer guest paths, not host paths (darlinghq/darling#665).
// Run with run-proc-regionpath-guest-host.sh, which cuts the region functions of proc_info.c into REGION_INC.

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/readline.h>

extern int __darling_vchroot(int dfd);

#define MAXPATHLEN 1024
#define BSD_O_RDONLY 0
#define VM_PROT_READ 1
#define VM_PROT_WRITE 2
#define VM_PROT_EXECUTE 4
#define SM_PRIVATE 2
#define SM_SHARED 4
#define __simple_sprintf sprintf

// the members of <sys/proc_info.h> the functions under test use
struct proc_regionwithpathinfo {
	struct { uint32_t pri_protection, pri_share_mode; uint64_t pri_offset, pri_address, pri_size; } prp_prinfo;
	struct { struct { struct { uint32_t vst_dev; uint64_t vst_ino; } vi_stat; } vip_vi; char vip_path[MAXPATHLEN]; } prp_vip;
};
struct proc_regionpath { uint64_t prpo_addr, prpo_regionlength; char prpo_path[MAXPATHLEN]; };

static char smaps[600];
static char opened[100];
static long bytes_read;

static int sys_open_nocancel(const char* path, int flags, int mode)
{
	(void)flags; (void)mode;
	snprintf(opened, sizeof(opened), "%s", path);
	bytes_read = 0;
	return open(smaps, O_RDONLY);
}
static void close_internal(int fd) { close(fd); }
int sys_read_nocancel(int fd, void* buffer, int length)
{
	int rv = read(fd, buffer, length);
	bytes_read += rv > 0 ? rv : 0;
	return rv;
}
static unsigned long long __simple_atoi(const char* s, const char** end) { return strtoull(s, (char**)end, 10); }
static unsigned long long __simple_atoi16(const char* s, const char** end) { return strtoull(s, (char**)end, 16); }

static bool parse_smaps_firstline(const char* line, uint64_t* pri_address, uint64_t* pri_size, uint32_t* pri_protection,
	uint32_t* pri_share_mode, uint64_t* pri_offset, uint32_t* vst_dev, uint64_t* vst_ino, const char** name);

#include REGION_INC

static int failures;

static void die(const char* what)
{
	printf("FAIL setup: %s: %s\n", what, strerror(errno));
	exit(2);
}

// a process whose one mapping, at 0x1000, has the maps name `name`
static void mapping(const char* header, const char* name)
{
	FILE* f = fopen(smaps, "w");
	if (!f)
		die(smaps);
	fprintf(f, "%s%s\nVmFlags: rd mr mw me\n", header, name);
	fclose(f);
}

// every flavor must answer `want` for the mapping called `name`; `error` is the expected failure instead
static void expect_with(const char* header, uint64_t address, const char* name, const char* want, int error)
{
	mapping(header, name);
	for (int only_vnodes = 0; only_vnodes < 2; only_vnodes++)
	{
		// PROC_PIDREGIONPATHINFO2 only answers regions that have a path
		if (only_vnodes && name[0] != '/')
			continue;
		struct proc_regionwithpathinfo ri;
		long rv = _proc_pidinfo_regionpathinfo(1, address, &ri, sizeof(ri), only_vnodes);
		long wanted = error ? error : (long)sizeof(ri);
		if (rv != wanted || (!error && strcmp(ri.prp_vip.vip_path, want) != 0))
		{
			failures++;
			printf("FAIL regionpathinfo%s \"%.60s\": rv=%ld, path \"%.60s\"\n", only_vnodes ? "2" : "", name, rv,
				rv == (long)sizeof(ri) ? ri.prp_vip.vip_path : "");
		}
	}
	struct proc_regionpath rp;
	long rv = _proc_pidinfo_regionpath(1, address, &rp, sizeof(rp));
	// a region with no file behind it has no region path
	long wanted = error ? error : name[0] != '/' ? -EINVAL : (long)strlen(want);
	if (rv != wanted || (rv >= 0 && strcmp(rp.prpo_path, want) != 0))
	{
		failures++;
		printf("FAIL regionpath \"%.60s\": rv=%ld, path \"%.60s\"\n", name, rv, rv >= 0 ? rp.prpo_path : "");
	}
}

// a header as the kernel pads it, up to the column of the name
#define HEADER "00001000-00002000 r-xp 00000000 08:01 42                                 "

static void expect(const char* name, const char* want)
{
	expect_with(HEADER, 0x1000, name, want, 0);
}

// a path of `len` bytes below `dir`
static void long_path(char* out, const char* dir, int len)
{
	int n = strlen(dir);
	memcpy(out, dir, n);
	memset(out + n, 'a', len - n);
	out[n] = '/';
	out[len] = '\0';
}

// a mapped file followed by an anonymous mapping: the latter has no path and is not backed by a vnode
static void check_anonymous(const char* prefix)
{
	FILE* f = fopen(smaps, "w");
	if (!f)
		die(smaps);
	fprintf(f, HEADER "%s/usr/lib/dyld\nVmFlags: rd mr mw me\n"
		"00003000-00004000 rw-p 00000000 00:00 0 \nVmFlags: rd wr mr mw me\n", prefix);
	fclose(f);

	struct proc_regionwithpathinfo ri;
	long rv = _proc_pidinfo_regionpathinfo(1, 0x3000, &ri, sizeof(ri), false);
	if (rv != (long)sizeof(ri) || ri.prp_vip.vip_path[0] != '\0')
	{
		failures++;
		printf("FAIL anonymous regionpathinfo: rv=%ld, path \"%.60s\"\n", rv, rv == (long)sizeof(ri) ? ri.prp_vip.vip_path : "");
	}
	rv = _proc_pidinfo_regionpathinfo(1, 0x3000, &ri, sizeof(ri), true);
	if (rv != -EINVAL)
	{
		failures++;
		printf("FAIL anonymous regionpathinfo2: rv=%ld, wanted EINVAL\n", rv);
	}
	struct proc_regionpath rp;
	rv = _proc_pidinfo_regionpath(1, 0x3000, &rp, sizeof(rp));
	if (rv != -EINVAL)
	{
		failures++;
		printf("FAIL anonymous regionpath: rv=%ld, wanted EINVAL\n", rv);
	}
}

// A process can have thousands of mappings, and the kernel walks the page tables for every one in smaps:
// a lookup reads maps, and only up to the mapping it answers.
static void check_cost(void)
{
	FILE* f = fopen(smaps, "w");
	if (!f)
		die(smaps);
	for (int i = 1; i <= 5000; i++)
		fprintf(f, "%08x-%08x r--p 00000000 08:01 42 /opt/file\n", i * 0x1000, (i + 1) * 0x1000);
	long size = ftell(f);
	fclose(f);

	struct proc_regionwithpathinfo ri;
	struct proc_regionpath rp;
	for (int flavor = 0; flavor < 3; flavor++)
	{
		long rv = flavor < 2 ? _proc_pidinfo_regionpathinfo(1, 0x1000, &ri, sizeof(ri), flavor) : _proc_pidinfo_regionpath(1, 0x1000, &rp, sizeof(rp));
		if (rv <= 0 || strcmp(opened, "/proc/1/maps") != 0 || bytes_read > size / 10)
		{
			failures++;
			printf("FAIL cost of flavor %d: rv=%ld, read %ld of %ld bytes of %s\n", flavor, rv, bytes_read, size, opened);
		}
	}
}

int main(void)
{
	const char* tmp = getenv("TMPDIR");
	char prefix[500], real[500], name[1600], want[1100];
	// a long prefix, so that a line can be cut while the guest path in it would still fit
	snprintf(prefix, sizeof(prefix), "%s/regionpath-%0200d-XXXXXX", tmp ? tmp : "/tmp", 0);
	if (!mkdtemp(prefix) || !realpath(prefix, real))
		die("prefix");
	snprintf(smaps, sizeof(smaps), "%s.smaps", real);

	int pfd = open(real, O_RDONLY | O_DIRECTORY);
	if (pfd < 0)
		die("open prefix");
	__darling_vchroot(pfd);
	close(pfd);

	snprintf(name, sizeof(name), "%s/usr/lib/dyld", real);
	expect(name, "/usr/lib/dyld");
	snprintf(name, sizeof(name), "%s/private/tmp/gone (deleted)", real);
	expect(name, "/private/tmp/gone (deleted)");
	expect("/opt/host/libc.so", "/Volumes/SystemRoot/opt/host/libc.so");
	// a host directory whose name only starts like the prefix's is not in the prefix
	snprintf(name, sizeof(name), "%sx/lib", real);
	snprintf(want, sizeof(want), "/Volumes/SystemRoot%sx/lib", real);
	expect(name, want);
	expect("[stack]", "[stack]");
	expect("", "");

	// the longest path that fits, and longer than the 1023 bytes of line the reader used to keep
	long_path(name, real, MAXPATHLEN - 1);
	expect(name, name + strlen(real));
	// a host path that no longer fits MAXPATHLEN once it names /Volumes/SystemRoot is refused, not cut
	long_path(name, "/opt", MAXPATHLEN - 19);
	expect_with(HEADER, 0x1000, name, "", -ENAMETOOLONG);
	// a guest path that would fit, on a line the reader has to cut
	long_path(name, real, strlen(real) + 1000);
	expect_with(HEADER, 0x1000, name, "", -ENAMETOOLONG);
	// as is one the line buffer cannot hold
	long_path(name, "/opt", 1500);
	expect_with(HEADER, 0x1000, name, "", -ENAMETOOLONG);

	check_anonymous(real);
	check_cost();

	unlink(smaps);
	rmdir(real);
	if (failures)
	{
		printf("FAILED %d\n", failures);
		return 1;
	}
	printf("PASS proc_pidinfo region paths\n");
	return 0;
}
