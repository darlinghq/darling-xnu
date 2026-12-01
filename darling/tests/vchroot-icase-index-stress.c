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

// Guest stress test of case-insensitive path lookup in a large directory (see vchroot-icase-index-stress.md): one
// process changes the directory (create, rename, unlink) while another looks names up in other cases, with
// threads that look up unchanged names meanwhile. Every lookup must agree with the directory as it is at the time of
// the call, the first one after each change included, whether or not the lookup keeps an index of the directory.

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#define STABLE 2000
#define WARM_LOOKUPS 600
#define ROUNDS 8
#define HAMMERS 3

static int failures;
static char dir[256];
static atomic_int stop;
static atomic_long hammered;
static pthread_mutex_t report_lock = PTHREAD_MUTEX_INITIALIZER;

#define CHECK(cond, ...) do { if (!(cond)) { pthread_mutex_lock(&report_lock); printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); failures++; pthread_mutex_unlock(&report_lock); } } while (0)

static void path(char* out, const char* name)
{
	snprintf(out, 512, "%s/%s", dir, name);
}

static void upper(char* s)
{
	for (; *s; s++)
		if (*s >= 'a' && *s <= 'z')
			*s -= 32;
}

static void touch(const char* name)
{
	char p[512];
	path(p, name);
	int fd = open(p, O_CREAT | O_WRONLY | O_EXCL, 0644);
	CHECK(fd >= 0, "create %s: %s", p, strerror(errno));
	if (fd >= 0)
		close(fd);
}

static void age_directory(void)
{
	struct timeval tv[2];
	gettimeofday(&tv[0], NULL);
	tv[0].tv_sec -= 3600;
	tv[1] = tv[0];
	CHECK(utimes(dir, tv) == 0, "utimes: %s", strerror(errno));
}

// whether the name, given in upper case, resolves to an existing entry
static int exists_upper(const char* name)
{
	char u[128], p[512];
	struct stat st;
	snprintf(u, sizeof u, "%s", name);
	upper(u);
	path(p, u);
	return stat(p, &st) == 0;
}

// Names that are never changed, looked up in another case by several threads while the directory changes
static void* hammer(void* arg)
{
	unsigned seed = (unsigned)(long)arg;
	char name[128], p[512];
	struct stat st;
	while (!atomic_load(&stop))
	{
		int i = rand_r(&seed) % STABLE;
		snprintf(name, sizeof name, "STABLE_%05d.DAT", i);
		path(p, name);
		if (stat(p, &st) != 0)
			CHECK(0, "%s (stored as Stable_%05d.Dat) not found: %s", name, i, strerror(errno));
		snprintf(name, sizeof name, "NOPE_%05d.DAT", i);
		path(p, name);
		if (stat(p, &st) == 0 || errno != ENOENT)
			CHECK(0, "%s found or wrong error: %s", name, strerror(errno));
		atomic_fetch_add(&hammered, 2);
	}
	return NULL;
}

// The lookups that make a settled directory be indexed: 12 scans of the unchanged directory, then plenty of lookups
static void warm(void)
{
	for (int i = 0; i < 40; i++)
	{
		char name[128];
		snprintf(name, sizeof name, "STABLE_%05d.DAT", i * 7);
		CHECK(exists_upper(name), "warm %s", name);
		snprintf(name, sizeof name, "WARM_MISSING_%d", i);
		CHECK(!exists_upper(name), "warm missing %s", name);
	}
	for (int i = 0; i < WARM_LOOKUPS; i++)
	{
		char name[128];
		snprintf(name, sizeof name, "STABLE_%05d.DAT", i * 3);
		CHECK(exists_upper(name), "indexed lookup of %s", name);
	}
}

// The child changes the directory on request: 'c' creates, 'r' renames, 'u' unlinks, with the number in the request
static void child_main(int req, int ack)
{
	char op, name[128], to[128], p[512], q[512];
	int n;
	while (read(req, &op, 1) == 1 && read(req, &n, sizeof n) == sizeof n)
	{
		char result = 'k';
		if (op == 'c')
		{
			snprintf(name, sizeof name, "Vol_%04d.Tmp", n);
			touch(name);
		}
		else if (op == 'r')
		{
			snprintf(name, sizeof name, "Vol_%04d.Tmp", n);
			snprintf(to, sizeof to, "Moved_%04d.Tmp", n);
			path(p, name);
			path(q, to);
			if (rename(p, q))
				result = 'e';
		}
		else if (op == 'u')
		{
			snprintf(name, sizeof name, "Vol_%04d.Tmp", n);
			path(p, name);
			if (unlink(p))
				result = 'e';
		}
		write(ack, &result, 1);
	}
	_exit(failures != 0);
}

static void ask(int req, int ack, char op, int n)
{
	char result = 0;
	write(req, &op, 1);
	write(req, &n, sizeof n);
	CHECK(read(ack, &result, 1) == 1 && result == 'k', "the other process could not do '%c' %d", op, n);
}

int main(int argc, char** argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	char tmpl[] = "/tmp/vchroot-icase-index-stress.XXXXXX";
	if (!mkdtemp(tmpl))
		return 2;
	strcpy(dir, tmpl);
	for (int i = 0; i < STABLE; i++)
	{
		char name[128];
		snprintf(name, sizeof name, "Stable_%05d.Dat", i);
		touch(name);
	}
	age_directory();

	int req[2], ack[2];
	if (pipe(req) || pipe(ack))
		return 2;
	pid_t pid = fork();
	if (pid == 0)
	{
		close(req[1]);
		close(ack[0]);
		child_main(req[0], ack[1]);
	}

	pthread_t threads[HAMMERS];
	for (long t = 0; t < HAMMERS; t++)
		pthread_create(&threads[t], NULL, hammer, (void*)(t + 1));

	for (int round = 0; round < ROUNDS; round++)
	{
		printf("round %d\n", round);
		// even rounds backdate the directory, odd ones wait for it to settle on its own
		if (round % 2 == 0)
			age_directory();
		else
			sleep(3);
		warm();

		char name[128];
		int base = round * 10;
		// a name that is missing, now in the index as missing, is created by the other process
		snprintf(name, sizeof name, "VOL_%04d.TMP", base);
		CHECK(!exists_upper(name), "%s exists before it is created", name);
		ask(req[1], ack[0], 'c', base);
		CHECK(exists_upper(name), "%s created by the other process is not found at once", name);

		// the index is rebuilt after the directory settles, then a rename: the old spelling goes, the new one comes
		if (round % 2 == 0)
			age_directory();
		else
			sleep(3);
		warm();
		CHECK(exists_upper(name), "%s after warm-up", name);
		ask(req[1], ack[0], 'r', base);
		CHECK(!exists_upper(name), "%s renamed by the other process is still found", name);
		snprintf(name, sizeof name, "MOVED_%04d.TMP", base);
		CHECK(exists_upper(name), "%s renamed by the other process is not found at once", name);

		// unlink
		if (round % 2 == 0)
			age_directory();
		else
			sleep(3);
		warm();
		CHECK(exists_upper(name), "%s after warm-up", name);
		snprintf(name, sizeof name, "Vol_%04d.Tmp", base + 1);
		ask(req[1], ack[0], 'c', base + 1);
		snprintf(name, sizeof name, "VOL_%04d.TMP", base + 1);
		CHECK(exists_upper(name), "%s created", name);
		if (round % 2 == 0)
			age_directory();
		else
			sleep(3);
		warm();
		ask(req[1], ack[0], 'u', base + 1);
		CHECK(!exists_upper(name), "%s unlinked by the other process is still found", name);

		// a burst of changes with no time to settle in between
		for (int k = 0; k < 20; k++)
		{
			int n = base + 100 + k;
			snprintf(name, sizeof name, "VOL_%04d.TMP", n);
			CHECK(!exists_upper(name), "%s exists before it is created", name);
			ask(req[1], ack[0], 'c', n);
			CHECK(exists_upper(name), "burst: %s not found at once", name);
			ask(req[1], ack[0], 'u', n);
			CHECK(!exists_upper(name), "burst: %s found after unlink", name);
		}
	}

	atomic_store(&stop, 1);
	for (int t = 0; t < HAMMERS; t++)
		pthread_join(threads[t], NULL);
	close(req[1]);
	int status = 0;
	waitpid(pid, &status, 0);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "the other process failed (status %d)", status);
	printf("%ld lookups by the other threads\n", (long)atomic_load(&hammered));

	char cmd[400];
	snprintf(cmd, sizeof cmd, "rm -r '%s'", dir);
	if (system(cmd))
		printf("could not remove %s\n", dir);
	if (failures)
	{
		printf("%d failure(s)\n", failures);
		return 1;
	}
	printf("PASS vchroot icase index stress\n");
	return 0;
}
