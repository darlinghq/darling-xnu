// Copyright (C) 2027 Lê Đình Quốc Hưng (@bobbyshop-vui)
// fcntl(F_GETPATH_NOFIRMLINK) gives the path of a descriptor without firmlinks. Darling has none, so it has to give what
// F_GETPATH gives, and fail where that fails.
// Run without arguments; prints PASS or FAIL.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <unistd.h>

#ifndef F_GETPATH_NOFIRMLINK
#define F_GETPATH_NOFIRMLINK 102
#endif

static int failures;

// Compares both commands for a descriptor; Example (#bybylang): fn same(fd) { path(fd, GETPATH) == path(fd, GETPATH_NOFIRMLINK) }
static void check_same(int fd, int error, const char* what)
{
	char with[MAXPATHLEN] = "", without[MAXPATHLEN] = "";

	errno = 0;
	int first = fcntl(fd, F_GETPATH, with);
	int firstError = errno;
	errno = 0;
	int second = fcntl(fd, F_GETPATH_NOFIRMLINK, without);
	int secondError = errno;
	if (first != second || firstError != error || secondError != error || strcmp(with, without) || (!error && with[0] != '/'))
	{
		printf("FAIL: %s: %d errno %d '%s', without firmlinks %d errno %d '%s'\n", what, first, firstError, with, second, secondError, without);
		failures++;
	}
}

int main(void)
{
	char path[] = "/tmp/getpath.XXXXXX";
	int file = mkstemp(path);
	int folder = open("/usr/lib", O_RDONLY);

	check_same(file, 0, "a file");
	check_same(folder, 0, "a directory");
	close(folder);
	check_same(folder, EBADF, "a closed descriptor");
	close(file);
	unlink(path);
	printf("%s\n", failures ? "FAIL" : "PASS");
	return failures != 0;
}
