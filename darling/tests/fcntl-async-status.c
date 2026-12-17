// fcntl(2) shares O_ASYNC and O_NONBLOCK between duplicates, while FD_CLOEXEC
// belongs to each descriptor. No signal recipient or I/O is needed to check
// the status flags.
//
// Build with the Darwin SDK:
//   clang -Wall -Wextra -o fcntl-async-status darling/tests/fcntl-async-status.c
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#define CHECK(x) do { \
	if (!(x)) { \
		fprintf(stderr, "FAIL line %d: %s (errno=%d)\n", __LINE__, #x, errno); \
		goto out; \
	} \
} while (0)

int main(void)
{
	int p[2] = { -1, -1 }, alias = -1, result = 1;
	CHECK(pipe(p) == 0);
	CHECK(fcntl(p[0], F_SETFD, FD_CLOEXEC) == 0);
	CHECK((alias = dup(p[0])) >= 0);
	int flags = fcntl(alias, F_GETFL);
	CHECK(flags >= 0 && !(flags & O_ASYNC));
	CHECK(fcntl(alias, F_SETFL, flags | O_ASYNC) == 0);
	flags = fcntl(p[0], F_GETFL);
	CHECK(flags >= 0 && (flags & O_ASYNC));

	CHECK(fcntl(alias, F_SETFL, flags | O_NONBLOCK) == 0);
	flags = fcntl(p[0], F_GETFL);
	CHECK(flags >= 0 && (flags & (O_ASYNC | O_NONBLOCK)) == (O_ASYNC | O_NONBLOCK));
	CHECK(fcntl(p[0], F_SETFL, flags & ~O_ASYNC) == 0);
	flags = fcntl(alias, F_GETFL);
	CHECK(flags >= 0 && (flags & (O_ASYNC | O_NONBLOCK)) == O_NONBLOCK);
	CHECK(fcntl(alias, F_SETFL, O_ASYNC) == 0);
	flags = fcntl(p[0], F_GETFL);
	CHECK(flags >= 0 && (flags & (O_ASYNC | O_NONBLOCK)) == O_ASYNC);
	CHECK(fcntl(p[0], F_GETFD) == FD_CLOEXEC && fcntl(alias, F_GETFD) == 0);

	puts("PASS fcntl asynchronous status");
	result = 0;
out:
	if (alias >= 0) close(alias);
	if (p[0] >= 0) close(p[0]);
	if (p[1] >= 0) close(p[1]);
	return result;
}
