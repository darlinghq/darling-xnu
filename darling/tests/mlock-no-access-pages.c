// Copyright (C) 2026 Lubos Dolezel
//
// mlock() on pages that cannot be read. Observed on macOS 26.7.3 and 10.14.4: it succeeds on PROT_NONE pages and
// on a span that has a PROT_NONE page in it (the pages are allocated, which is all mlock(2) asks for).
#include <errno.h>
#include <stdio.h>
#include <sys/mman.h>

#define PG 0x1000

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	void *n = mmap(NULL, 4 * PG, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
	errno = 0;
	int r = mlock(n, 4 * PG);
	CHECK(r == 0, "mlock of PROT_NONE pages: r=%d errno=%d", r, errno);
	if (r == 0)
		munlock(n, 4 * PG);

	char *g = mmap(NULL, 4 * PG, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	mprotect(g + PG, PG, PROT_NONE);
	errno = 0;
	r = mlock(g, 4 * PG);
	CHECK(r == 0, "mlock of a span with a PROT_NONE page: r=%d errno=%d", r, errno);
	if (r == 0)
		munlock(g, 4 * PG);

	printf(failures ? "FAILED\n" : "PASS\n");
	return failures ? 1 : 0;
}
