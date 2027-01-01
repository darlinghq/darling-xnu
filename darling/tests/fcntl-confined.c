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

// F_SETCONFINED and F_GETCONFINED (see fcntl-confined.md).
//
// Build with the Darwin SDK:
//   clang -Wall -Wextra -o fcntl-confined darling/tests/fcntl-confined.c
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

// Not in the public SDK headers.
#ifndef F_SETCONFINED
#define F_SETCONFINED 95
#endif
#ifndef F_GETCONFINED
#define F_GETCONFINED 96
#endif
#ifndef O_CLOFORK
#define O_CLOFORK 0x08000000
#endif
#ifndef FD_CLOFORK
#define FD_CLOFORK 2
#endif

static int failures;

static void expect(int line, const char* what, int got, int expected, int expected_errno)
{
	int error = errno;
	if (got != expected || (got < 0 && error != expected_errno)) {
		fprintf(stderr, "FAIL line %d: %s gave %d (errno %d), expected %d (errno %d)\n",
			line, what, got, got < 0 ? error : 0, expected, expected < 0 ? expected_errno : 0);
		failures++;
	}
}

#define EXPECT(call, expected, expected_errno) do { \
	errno = 0; \
	expect(__LINE__, #call, (call), (expected), (expected_errno)); \
} while (0)

int main(void)
{
	char path[] = "/tmp/fcntl-confined-XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0) {
		perror("mkstemp");
		return 1;
	}
	close(fd);

	// A file opened with O_CLOFORK can be confined; the mark can't be removed.
	fd = open(path, O_RDWR | O_CLOFORK);
	if (fd < 0) {
		perror("open");
		return 1;
	}
	EXPECT(fcntl(fd, F_GETCONFINED), 0, 0);
	EXPECT(fcntl(fd, F_SETCONFINED, 0), -1, EPERM);
	EXPECT(fcntl(fd, F_SETCONFINED, 1), 0, 0);
	EXPECT(fcntl(fd, F_GETCONFINED), 1, 0);
	// any value other than 0 confines; confining again succeeds
	EXPECT(fcntl(fd, F_SETCONFINED, 2), 0, 0);
	EXPECT(fcntl(fd, F_SETCONFINED, 0), -1, EPERM);
	EXPECT(fcntl(fd, F_GETCONFINED), 1, 0);
	// the mark belongs to the open file: descriptors made from it share it
	int copy = dup(fd);
	EXPECT(copy >= 0, 1, 0);
	EXPECT(fcntl(copy, F_GETCONFINED), 1, 0);
	int high = fcntl(fd, F_DUPFD, 40);
	EXPECT(high >= 40, 1, 0);
	EXPECT(fcntl(high, F_GETCONFINED), 1, 0);
	int other = open(path, O_RDWR);
	EXPECT(other >= 0, 1, 0);
	EXPECT(fcntl(other, F_GETCONFINED), 0, 0);
	EXPECT(dup2(fd, other), other, 0);
	EXPECT(fcntl(other, F_GETCONFINED), 1, 0);
	close(other);
	close(high);
	close(copy);

	// a number that is reused for another open file is not confined
	int number = fd;
	close(fd);
	fd = open(path, O_RDWR);
	EXPECT(fd, number, 0);
	EXPECT(fcntl(fd, F_GETCONFINED), 0, 0);
	// the file itself was not changed: another open of it is not confined
	close(fd);

	// F_SETFD takes FD_CLOFORK and unknown bits, but F_GETFD only reports FD_CLOEXEC
	fd = open(path, O_RDWR);
	EXPECT(fcntl(fd, F_SETFD, FD_CLOFORK | FD_CLOEXEC), 0, 0);
	EXPECT(fcntl(fd, F_GETFD), FD_CLOEXEC, 0);
	EXPECT(fcntl(fd, F_SETFD, 0), 0, 0);
	EXPECT(fcntl(fd, F_GETFD), 0, 0);
	EXPECT(fcntl(fd, F_SETFD, 4), 0, 0);
	EXPECT(fcntl(fd, F_GETFD), 0, 0);
	close(fd);

	// a new pipe is not confined
	int pipes[2];
	EXPECT(pipe(pipes), 0, 0);
	EXPECT(fcntl(pipes[0], F_GETCONFINED), 0, 0);
	close(pipes[0]);
	close(pipes[1]);

	// descriptors that are not open
	EXPECT(fcntl(9999, F_GETCONFINED), -1, EBADF);
	EXPECT(fcntl(9999, F_SETCONFINED, 1), -1, EBADF);
	EXPECT(fcntl(-1, F_SETCONFINED, 0), -1, EBADF);

	unlink(path);
	if (failures)
		return 1;
	printf("PASS\n");
	return 0;
}
