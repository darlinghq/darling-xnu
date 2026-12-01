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

// Host test of the case-insensitive lookup in a large directory (see vchroot-icase-index.md). It includes
// vchroot_userspace.c in its TEST configuration and counts the getdents64 calls the lookups make.

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static long getdents_calls;

static long counting_syscall(long nr, ...)
{
	va_list ap;
	long a[6];
	va_start(ap, nr);
	for (int i = 0; i < 6; i++)
		a[i] = va_arg(ap, long);
	va_end(ap);
	if (nr == __NR_getdents64)
		getdents_calls++;
	return (syscall)(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
}

#define syscall(...) counting_syscall(__VA_ARGS__)
#define LINUX_AT_SYMLINK_NOFOLLOW AT_SYMLINK_NOFOLLOW
#define main vchroot_tool_main
#include "../src/libsystem_kernel/emulation/src/linux_premigration/vchroot_userspace.c"
#undef main
#undef syscall

// revisions without the directory index have no arena: expect what a revision with a roomy one would do
#ifndef ICASE_ARENA_BYTES
#define ICASE_ARENA_BYTES (4u << 20)
#endif

static int failures;
static char root[256];

#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

static void expand(const char* in, char* out)
{
	struct vchroot_expand_args a = { .dfd = -100, .flags = 0 };
	strcpy(a.path, in);
	int rv = vchroot_expand(&a);
	CHECK(rv == 0, "expand %s: %d", in, rv);
	strcpy(out, a.path);
}

// `in` must expand to <prefix>/data/<want>
static void expect(const char* in, const char* want)
{
	char out[4096], full[4096];
	expand(in, out);
	snprintf(full, sizeof full, "%s/data/%s", root, want);
	CHECK(strcmp(out, full) == 0, "%s -> %s, want %s", in, out, full);
}

static void data_path(char* out, const char* name)
{
	snprintf(out, 600, "%s/data/%s", root, name);
}

static void make(const char* name)
{
	char p[600];
	data_path(p, name);
	int fd = open(p, O_CREAT | O_WRONLY, 0644);
	CHECK(fd >= 0, "create %s: %s", p, strerror(errno));
	close(fd);
}

// Moves the directory's modification time into the past, so that answers about it may be remembered
static void age(void)
{
	char p[600];
	struct timespec ts[2];
	data_path(p, "");
	clock_gettime(CLOCK_REALTIME, &ts[0]);
	ts[0].tv_sec -= 3600;
	ts[1] = ts[0];
	CHECK(utimensat(AT_FDCWD, p, ts, 0) == 0, "utimensat: %s", strerror(errno));
}

// Looks up enough different names that the directory is scanned often enough to be indexed
static void warm(void)
{
	char in[64];
	for (int i = 0; i < 12; i++)
	{
		snprintf(in, sizeof in, "/data/WARM_%d", i);
		expect(in, in + 6);
	}
}

// What a scan of the directory finds: the first entry that is equivalent, in directory order
static void reference(const char* comp, char* out)
{
	char p[600];
	data_path(p, "");
	DIR* d = opendir(p);
	struct dirent* e;
	strcpy(out, comp);
	while (d && (e = readdir(d)))
	{
		if (darling_names_equivalent(e->d_name, comp))
		{
			strcpy(out, e->d_name);
			break;
		}
	}
	if (d)
		closedir(d);
}

#define BIG 5000
// whether the build's arena holds a 5000 name directory
#define ROOMY (ICASE_ARENA_BYTES >= (1u << 20))

static void lookups_of_many_names(void)
{
	char in[600], want[600];

	for (int pass = 0; pass < 3; pass++)
	{
		long before = getdents_calls;
		for (int i = 0; i < BIG; i++)
		{
			snprintf(in, sizeof in, "/data/ASSET_%05d.JSON", i);
			snprintf(want, sizeof want, "Asset_%05d.Json", i);
			expect(in, want);
			snprintf(in, sizeof in, "/data/NOPE_%05d.JSON", i);
			snprintf(want, sizeof want, "NOPE_%05d.JSON", i);
			expect(in, want);
		}
		long used = getdents_calls - before;
		printf("pass %d: %ld getdents64 calls for %d lookups\n", pass, used, 2 * BIG);
		// a few scans, then one read of the directory builds the index; without it every lookup reads the directory
		if (ROOMY)
			CHECK(used < 500, "pass %d made %ld getdents64 calls", pass, used);
	}
}

static void follows_changes(void)
{
	char out[4096], ref[600];

	// a missing name stays missing until it exists, in any spelling
	expect("/data/NEWFILE.TXT", "NEWFILE.TXT");
	make("Newfile.txt");
	expect("/data/NEWFILE.TXT", "Newfile.txt");
	age();
	warm();
	for (int i = 0; i < 12; i++)
		expect("/data/NEWFILE.TXT", "Newfile.txt");

	// removal and rename
	char p[600], q[600];
	data_path(p, "Asset_00007.Json");
	CHECK(unlink(p) == 0, "unlink");
	age();
	warm();
	for (int i = 0; i < 12; i++)
		expect("/data/ASSET_00007.JSON", "ASSET_00007.JSON");
	data_path(p, "Asset_00008.Json");
	data_path(q, "Renamed.Json");
	CHECK(rename(p, q) == 0, "rename");
	age();
	warm();
	for (int i = 0; i < 12; i++)
	{
		expect("/data/ASSET_00008.JSON", "ASSET_00008.JSON");
		expect("/data/RENAMED.JSON", "Renamed.Json");
	}

	// another process changes the directory
	expect("/data/CHILD.TXT", "CHILD.TXT");
	pid_t pid = fork();
	if (pid == 0)
	{
		vchroot_icase_postfork_child();
		int before = failures;
		make("Child.txt");
		age();
	warm();
		_exit(failures != before);
	}
	int status;
	waitpid(pid, &status, 0);
	CHECK(status == 0, "child failed");
	warm();
	for (int i = 0; i < 12; i++)
		expect("/data/CHILD.TXT", "Child.txt");

	// the first of several equivalent names wins, as it does in a scan
	make("Dup.txt");
	make("dup.TXT");
	age();
	warm();
	for (int i = 0; i < 12; i++)
	{
		reference("DUP.TXT", ref);
		expect("/data/DUP.TXT", ref);
	}

	// a name that is not ASCII is equivalent to ASCII ones (the Kelvin sign is a K) and to other spellings of itself
	make("\xE2\x84\xAA" "elvin.txt");
	make("caf\xC3\xA9.txt");
	make("Kilo.txt");
	make("\xE2\x84\xAA" "ilo.TXT"); // the same name as Kilo.txt, and the first to be found if it comes first
	age();
	warm();
	for (int i = 0; i < 12; i++)
	{
		expect("/data/Kelvin.TXT", "\xE2\x84\xAA" "elvin.txt");
		expect("/data/CAFE\xCC\x81.TXT", "caf\xC3\xA9.txt");
		expect("/data/CAF\xC3\x89.txt", "caf\xC3\xA9.txt");
		reference("KILO.TXT", ref);
		expect("/data/KILO.TXT", ref);
		expect("/data/\xE2\x84\xAA" "ILO.TXT", ref);
	}

	// the indexed answers survive a fork, and the child's changes are seen by the child
	pid = fork();
	if (pid == 0)
	{
		vchroot_icase_postfork_child();
		expand("/data/ASSET_00100.JSON", out);
		_exit(strstr(out, "Asset_00100.Json") == NULL);
	}
	waitpid(pid, &status, 0);
	CHECK(status == 0, "child lookup failed");
}

// Two directories that do not fit the arena together take turns
static void alternating_directories(void)
{
	const char* dirs[2] = { "other", "other2" };
	const char* stems[2] = { "File_%04d.Bin", "Item_%04d.Dat" };
	char p[600], name[64], in[128], out[4096], full[4096];
	struct timespec ts[2];

	clock_gettime(CLOCK_REALTIME, &ts[0]);
	ts[0].tv_sec -= 3600;
	ts[1] = ts[0];
	for (int d = 0; d < 2; d++)
	{
		snprintf(p, sizeof p, "%s/%s", root, dirs[d]);
		mkdir(p, 0755);
		for (int i = 0; i < 1500; i++)
		{
			snprintf(name, sizeof name, "../%s/", dirs[d]);
			snprintf(name + strlen(name), sizeof name - strlen(name), stems[d], i);
			make(name);
		}
		utimensat(AT_FDCWD, p, ts, 0);
	}
	for (int pass = 0; pass < 20; pass++)
	{
		for (int i = 0; i < 1500; i += 7)
		{
			for (int d = 0; d < 2; d++)
			{
				char spelled[64], stored[64];
				snprintf(stored, sizeof stored, stems[d], i);
				for (int k = 0; stored[k]; k++)
					spelled[k] = stored[k] >= 'a' && stored[k] <= 'z' ? stored[k] - 32 : stored[k], spelled[k + 1] = 0;
				snprintf(in, sizeof in, "/%s/%s", dirs[d], spelled);
				expand(in, out);
				snprintf(full, sizeof full, "%s/%s/%s", root, dirs[d], stored);
				CHECK(strcmp(out, full) == 0, "%s -> %s", in, out);
			}
		}
	}
}

int main(void)
{
	char tmpl[] = "/tmp/vchroot-icase-index.XXXXXX";
	if (!mkdtemp(tmpl))
		return 2;
	strcpy(root, tmpl);

	char p[600], name[64];
	data_path(p, "");
	mkdir(p, 0755);
	for (int i = 0; i < BIG; i++)
	{
		snprintf(name, sizeof name, "Asset_%05d.Json", i);
		make(name);
	}
	age();

	int dfd = open(root, O_RDONLY | O_DIRECTORY);
	__darling_vchroot(dfd);
	close(dfd);

	lookups_of_many_names();
	follows_changes();
	alternating_directories();

	char cmd[400];
	snprintf(cmd, sizeof cmd, "rm -r '%s'", root);
	if (system(cmd))
		printf("could not remove %s\n", root);
	if (failures)
		return 1;
	printf("PASS vchroot icase index\n");
	return 0;
}
