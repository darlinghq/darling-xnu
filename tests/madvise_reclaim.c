// Copyright (C) 2026 Lubos Dolezel
// Memory given up with MADV_FREE_REUSABLE keeps its contents until the system needs it or until it is used again, and
// MADV_FREE_REUSE with a write takes it back. In Darling the host must be able to reclaim such memory also where
// it is not backed by huge pages, in a forked child too; this part reads the host's smaps and is skipped on macOS.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define REGION (1024 * 1024ul)
#define COUNT 32

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL: %s (line %d)\n", #c, __LINE__); failures++; } } while (0)

// what the host can take back at once, in KB; -1 if this is not Darling
static long reclaimable(void)
{
	FILE *f = fopen("/Volumes/SystemRoot/proc/self/smaps_rollup", "r");
	char line[256];
	long kb = -1;

	if (f == NULL)
		return -1;
	while (fgets(line, sizeof(line), f) != NULL)
		sscanf(line, "LazyFree: %ld kB", &kb);
	fclose(f);
	return kb;
}

static char *regions[COUNT];

static void check(const char *who)
{
	const long before = reclaimable();
	size_t page = (size_t) getpagesize(), hinted = 0;

	for (int i = 0; i < COUNT; i++)
	{
		memset(regions[i], i + 1, REGION);
		// every other 16 KB, as an allocator does with memory freed here and there
		for (size_t at = 0; at + 4 * page <= REGION; at += 8 * page)
		{
			CHECK(madvise(regions[i] + at, 4 * page, MADV_FREE_REUSABLE) == 0);
			hinted += 4 * page;
		}
	}

	const long after = reclaimable();
	if (after >= 0)
	{
		printf("%s: %zu KB hinted, %ld KB reclaimable\n", who, hinted / 1024, after - before);
		CHECK(after - before >= (long) (hinted / 1024) * 9 / 10);
	}

	for (int i = 0; i < COUNT; i++)
	{
		for (size_t at = 0; at + 4 * page <= REGION; at += 8 * page)
		{
			// either the old contents or zeroes, page by page
			CHECK(regions[i][at] == i + 1 || regions[i][at] == 0);
			CHECK(madvise(regions[i] + at, 4 * page, MADV_FREE_REUSE) == 0);
			memset(regions[i] + at, 50 + i, 4 * page);
			CHECK(regions[i][at + 4 * page] == i + 1);
		}
	}
	if (after >= 0)
		CHECK(reclaimable() - before < (long) (hinted / 1024) / 10);
	for (int i = 0; i < COUNT; i++)
		CHECK(regions[i][0] == 50 + i && regions[i][4 * page - 1] == 50 + i);
}

int main(void)
{
	// regions with a gap after each are too short for a huge page
	char *base = mmap(NULL, COUNT * 2 * REGION, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
	int status;

	if (base == MAP_FAILED)
		return 1;
	for (int i = 0; i < COUNT; i++)
	{
		regions[i] = base + i * 2 * REGION;
		if (mprotect(regions[i], REGION, PROT_READ | PROT_WRITE) != 0)
			return 1;
	}

	check("parent");

	fflush(stdout);
	pid_t child = fork();
	if (child == 0)
	{
		// a program may close every descriptor it can
		failures = 0;
		for (int fd = 3; fd < 2000; fd++)
			close(fd);
		check("child");
		fflush(stdout);
		_exit(failures != 0);
	}
	CHECK(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);

	check("parent again");
	puts(failures ? "FAIL" : "PASS");
	return failures != 0;
}
