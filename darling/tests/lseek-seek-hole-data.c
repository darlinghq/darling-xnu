// lseek with SEEK_HOLE and SEEK_DATA.
//
// Darwin's SEEK_HOLE is 3 and its SEEK_DATA 4; Linux has them the other way
// round. Passing whence straight through made SEEK_HOLE behave as SEEK_DATA
// and the reverse: on a file with no holes, SEEK_HOLE from 0 answered 0
// instead of the file's size.
//
// Build inside Darling or cross-compile against the SDK:
//   clang -o lseek-seek-hole-data darling/tests/lseek-seek-hole-data.c
// Exits 0 on success, non-zero on failure.

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
	char path[] = "/tmp/lseek-seek-hole-data.XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0) {
		perror("mkstemp");
		return 1;
	}
	unlink(path);

	char data[4096];
	memset(data, 'x', sizeof(data));
	if (write(fd, data, sizeof(data)) != sizeof(data)) {
		perror("write");
		return 1;
	}

	int failed = 0;
	off_t off = lseek(fd, 0, SEEK_DATA);
	if (off != 0) {
		fprintf(stderr, "FAIL: SEEK_DATA from 0 = %lld, expected 0\n", (long long)off);
		failed = 1;
	}
	// the end of the file is a hole, so there is always one at or before it
	off = lseek(fd, 0, SEEK_HOLE);
	if (off != sizeof(data)) {
		fprintf(stderr, "FAIL: SEEK_HOLE from 0 = %lld, expected %zu\n", (long long)off, sizeof(data));
		failed = 1;
	}

	if (!failed)
		printf("PASS\n");
	return failed;
}
