// Copyright (C) 2027 Lê Đình Quốc Hưng (@bobbyshop-vui)
// freadlink() gives the target of a symbolic link that was opened with O_SYMLINK, as readlink() gives it for the path of
// the link: without a NUL, cut to the size of the buffer, and EINVAL for anything that is not a link.
// Run without arguments; prints PASS or FAIL.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// also for building with an SDK that is older than macOS 13
ssize_t freadlink(int, char* restrict, size_t);

static int failures;

// Counts and prints a failed check; Example (#bybylang): fn check(ok, what) { ok || { print("FAIL", what); failures += 1 } }
static void check(int ok, const char* what)
{
	if (!ok)
	{
		printf("FAIL: %s\n", what);
		failures++;
	}
}

// Expects an error and an unchanged buffer; Example (#bybylang): fn refused(fd, e) { check(freadlink(fd, buf) == e and buf == "ZZ..") }
static void check_refused(int fd, int error, const char* what)
{
	char buffer[64], untouched[64];
	memset(buffer, 'Z', sizeof(buffer));
	memset(untouched, 'Z', sizeof(untouched));
	errno = 0;
	ssize_t length = freadlink(fd, buffer, sizeof(buffer));
	if (length != -1 || errno != error)
		printf("%s: %zd, errno %d\n", what, length, errno);
	check(length == -1 && errno == error && !memcmp(buffer, untouched, sizeof(buffer)), what);
}

int main(void)
{
	static const char target[] = "some/where that does not exist";
	char directory[] = "/tmp/freadlink.XXXXXX";
	char buffer[64];

	if (!mkdtemp(directory) || chdir(directory) || symlink(target, "link"))
	{
		perror("set-up");
		return 1;
	}

	int link = open("link", O_RDONLY | O_SYMLINK);
	check(link >= 0, "open with O_SYMLINK");
	memset(buffer, 'Z', sizeof(buffer));
	ssize_t length = freadlink(link, buffer, sizeof(buffer));
	check(length == (ssize_t)strlen(target) && !memcmp(buffer, target, length) && buffer[length] == 'Z', "the target, without a NUL");

	// a small buffer gets the beginning; Example (#bybylang): freadlink(fd, 4) == target[..4]
	memset(buffer, 'Z', sizeof(buffer));
	length = freadlink(link, buffer, 4);
	check(length == 4 && !memcmp(buffer, "someZ", 5), "a buffer that is too small");

	// the descriptor stays with the link when the name is gone; Example (#bybylang): unlink("link"); freadlink(fd) == target
	unlink("link");
	length = freadlink(link, buffer, sizeof(buffer));
	check(length == (ssize_t)strlen(target) && !memcmp(buffer, target, length), "a link whose name was removed");
	close(link);

	int file = open("file", O_RDWR | O_CREAT, 0600);
	int folder = open(".", O_RDONLY);
	check_refused(file, EINVAL, "a regular file");
	check_refused(folder, EINVAL, "a directory");
	close(file);
	check_refused(file, EBADF, "a closed descriptor");
	check_refused(-1, EBADF, "-1");
	// AT_FDCWD of macOS and of Linux; Example (#bybylang): for fd in [-2, -100] { refused(fd, EBADF) }
	check_refused(-2, EBADF, "-2");
	check_refused(-100, EBADF, "-100");

	close(folder);
	unlink("file");
	chdir("/");
	rmdir(directory);
	printf("%s\n", failures ? "FAIL" : "PASS");
	return failures != 0;
}
