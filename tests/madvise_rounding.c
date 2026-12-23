// Copyright (C) 2026 Lubos Dolezel
// madvise() widens its range to whole pages instead of rejecting an
// unaligned address, treats length 0 as a no-op, and reports EINVAL for a
// range that is not entirely mapped. Expected values are
// black-box observations of macOS 26.7.3 x86_64.
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL: %s (line %d, errno %d)\n", #c, __LINE__, errno); failures++; } } while (0)

int main(void)
{
	size_t pg = (size_t) getpagesize();
	char *p = mmap(NULL, 3 * pg, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	CHECK(p != MAP_FAILED);
	CHECK(munmap(p + 2 * pg, pg) == 0);
	memset(p, 7, 2 * pg);

	// unaligned start succeeds for each hint, and the data stays intact
	CHECK(madvise(p + 1, pg, MADV_WILLNEED) == 0);
	CHECK(madvise(p + 100, 10, MADV_FREE_REUSABLE) == 0);
	CHECK(madvise(p + 100, 10, MADV_FREE_REUSE) == 0);
	CHECK(madvise(p + 1, pg, MADV_FREE_REUSE) == 0);
	CHECK(p[0] == 7 && p[pg] == 7);

	// a range that is or runs into an unmapped page
	errno = 0;
	CHECK(madvise(p + 2 * pg, pg, MADV_FREE_REUSE) == -1 && errno == EINVAL);
	errno = 0;
	CHECK(madvise(p + pg + 1, pg, MADV_FREE_REUSE) == -1 && errno == EINVAL);

	// test_quirk_madvise_unmapped_einval: a hole at the start, in the middle, at the end and everywhere
	const int advices[] = { MADV_NORMAL, MADV_RANDOM, MADV_SEQUENTIAL, MADV_WILLNEED, MADV_DONTNEED, MADV_FREE,
		MADV_ZERO_WIRED_PAGES, MADV_FREE_REUSABLE, MADV_FREE_REUSE, MADV_CAN_REUSE };
	const struct { int prot, flags; } kinds[] = { { PROT_READ | PROT_WRITE, MAP_PRIVATE }, { PROT_READ | PROT_WRITE, MAP_SHARED },
		{ PROT_READ, MAP_PRIVATE } };
	for (size_t i = 0; i < 3 * sizeof(advices) / sizeof(advices[0]); i++) {
		const int advice = advices[i / 3], kind = i % 3;
		for (int hole = 0; hole < 4; hole++) {
			char *q = mmap(NULL, 3 * pg, kinds[kind].prot, MAP_ANON | kinds[kind].flags, -1, 0);
			CHECK(q != MAP_FAILED);
			CHECK(madvise(q, 3 * pg, advice) == 0);
			CHECK(munmap(hole < 3 ? q + hole * pg : q, hole < 3 ? pg : 3 * pg) == 0);
			errno = 0;
			if (madvise(q, 3 * pg, advice) != -1 || errno != EINVAL) {
				printf("FAIL: advice %d, memory %d, hole %d: errno %d\n", advice, kind, hole, errno);
				failures++;
			}
			if (hole < 3)
				munmap(q, 3 * pg);
		}
	}

	// zero length is a no-op even when the address is unaligned
	CHECK(madvise(p + 1, 0, MADV_FREE_REUSE) == 0);

	if (failures) return 1;
	printf("PASS\n");
	return 0;
}
