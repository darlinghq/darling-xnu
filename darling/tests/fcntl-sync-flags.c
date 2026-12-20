// Synchronization modes requested by open(2) remain observable through a
// duplicate and after changing O_NONBLOCK with fcntl(2). This checks flags,
// not storage durability. O_SYNC provides the stronger mode when both are set.
//
// Build with the Darwin SDK:
//   clang -Wall -Wextra -o fcntl-sync-flags darling/tests/fcntl-sync-flags.c
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define CHECK(x) do { \
	if (!(x)) { \
		fprintf(stderr, "FAIL line %d: %s (errno=%d)\n", __LINE__, #x, errno); \
		goto out; \
	} \
} while (0)

int main(void)
{
	const struct { int requested, mask, expected; } cases[] = {
		{ 0, O_SYNC | O_DSYNC, 0 },
		{ O_DSYNC, O_SYNC | O_DSYNC, O_DSYNC },
		{ O_SYNC, O_SYNC, O_SYNC },
		{ O_SYNC | O_DSYNC, O_SYNC, O_SYNC },
	};
	char path[] = "/tmp/fcntl-sync-XXXXXX";
	int fd = mkstemp(path), alias = -1, result = 1;
	if (fd < 0) {
		perror("mkstemp");
		return 1;
	}
	close(fd);
	fd = -1;

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		fd = open(path, O_RDWR | cases[i].requested);
		CHECK(fd >= 0 && (alias = dup(fd)) >= 0);
		int flags = fcntl(alias, F_GETFL);
		CHECK(flags >= 0 && (flags & cases[i].mask) == cases[i].expected);
		CHECK(fcntl(alias, F_SETFL, flags | O_NONBLOCK) == 0);
		flags = fcntl(fd, F_GETFL);
		CHECK(flags >= 0 && (flags & (cases[i].mask | O_NONBLOCK)) ==
			(cases[i].expected | O_NONBLOCK));
		close(alias);
		alias = -1;
		close(fd);
		fd = -1;
	}
	puts("PASS fcntl synchronization flags");
	result = 0;
out:
	if (alias >= 0) close(alias);
	if (fd >= 0) close(fd);
	unlink(path);
	return result;
}
