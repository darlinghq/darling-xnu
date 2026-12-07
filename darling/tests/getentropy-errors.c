// getentropy() must report failure instead of leaving the buffer unfilled.
//
// The emulation compared getrandom()'s int result with the unsigned size, so a
// negative errno (a bad buffer pointer, an interrupted call) converted to a huge
// unsigned value, passed the length check and made getentropy() return 0 with
// the caller's buffer untouched: arc4random() could then seed from stale stack
// bytes. A bad pointer must fail with EFAULT, as the copyout in the macOS
// kernel does.
//
// Build inside Darling or cross-compile against the SDK:
//   clang -o getentropy-errors darling/tests/getentropy-errors.c
// Exits 0 on success, non-zero on failure.

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/random.h>
#include <unistd.h>

static int failures;

static void check(bool ok, const char *what)
{
	if (!ok) {
		fprintf(stderr, "FAIL: %s (errno=%d: %s)\n", what, errno, strerror(errno));
		failures++;
	} else {
		printf("PASS: %s\n", what);
	}
}

int main(void)
{
	unsigned char buf[256];
	unsigned char poison[256];
	memset(poison, 0xA5, sizeof(poison));

	// Not in the address space of any process: the kernel cannot write to it.
	errno = 0;
	check(getentropy((void *)1, 32) == -1 && errno == EFAULT,
		"getentropy(bad pointer) fails with EFAULT");

	memcpy(buf, poison, sizeof(buf));
	check(getentropy(buf, sizeof(buf)) == 0, "getentropy(256 bytes) succeeds");
	// 256 random bytes all equal to the poison byte: probability 2^-2048.
	check(memcmp(buf, poison, sizeof(buf)) != 0, "getentropy(256 bytes) fills the buffer");

	memcpy(buf, poison, sizeof(buf));
	check(getentropy(buf, 0) == 0, "getentropy(0 bytes) succeeds");
	check(memcmp(buf, poison, sizeof(buf)) == 0, "getentropy(0 bytes) leaves the buffer alone");

	return failures != 0;
}
