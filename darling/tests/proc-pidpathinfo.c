/* Copyright (C) 2026 Lubos Dolezel */
// proc_pidinfo() with PROC_PIDPATHINFO: like the kernel's proc_info(), it returns 0 when it has written the
// path, not a length; proc_pidpath() is what measures the string. Sizes and processes that do not exist fail.
#include <errno.h>
#include <libproc.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/proc_info.h>
#include <unistd.h>

#ifndef PROC_PIDPATHINFO
#define PROC_PIDPATHINFO 11
#endif

int __proc_info(int callnum, int pid, int flavor, uint64_t arg, void* buffer, int buffersize);

static int failures;

static void check(int ok, const char* what, long got, int error)
{
	printf("%s: %s (returned %ld, errno %d)\n", ok ? "PASS" : "FAIL", what, got, error);
	failures += !ok;
}

int main(void)
{
	char expected[PROC_PIDPATHINFO_MAXSIZE] = "", path[PROC_PIDPATHINFO_MAXSIZE] = "", exact[PROC_PIDPATHINFO_MAXSIZE];
	int length = proc_pidpath(getpid(), expected, sizeof(expected));
	check(length > 0 && (size_t)length == strlen(expected), "proc_pidpath() returns the length", length, errno);

	errno = 0;
	int ret = proc_pidinfo(getpid(), PROC_PIDPATHINFO, 0, path, sizeof(path));
	check(ret == 0 && errno == 0 && strcmp(path, expected) == 0, "proc_pidinfo() returns 0 and the path", ret, errno);

	errno = 0;
	ret = __proc_info(2, getpid(), PROC_PIDPATHINFO, 0, path, sizeof(path));
	check(ret == 0 && errno == 0, "__proc_info() returns 0", ret, errno);

	// the smallest size is MAXPATHLEN; the rest of the buffer is cleared
	memset(exact, 'x', sizeof(exact));
	errno = 0;
	ret = __proc_info(2, getpid(), PROC_PIDPATHINFO, 0, exact, 1024);
	check(ret == 0 && strcmp(exact, expected) == 0 && exact[1023] == '\0' && exact[1024] == 'x', "a buffer of 1024 bytes", ret, errno);

	errno = 0;
	ret = __proc_info(2, getpid(), PROC_PIDPATHINFO, 0, path, 1023);
	check(ret == -1 && errno == ENOMEM, "a buffer of 1023 bytes fails with ENOMEM", ret, errno);

	errno = 0;
	ret = __proc_info(2, getpid(), PROC_PIDPATHINFO, 0, path, 0);
	check(ret == -1 && errno == ENOMEM, "an empty buffer fails with ENOMEM", ret, errno);

	errno = 0;
	ret = __proc_info(2, getpid(), PROC_PIDPATHINFO, 0, NULL, sizeof(path));
	check(ret == -1 && errno == EFAULT, "no buffer fails with EFAULT", ret, errno);

	errno = 0;
	ret = __proc_info(2, getpid(), PROC_PIDPATHINFO, 0, path, PROC_PIDPATHINFO_MAXSIZE + 1);
	check(ret == -1 && errno == EOVERFLOW, "a buffer above PROC_PIDPATHINFO_MAXSIZE fails with EOVERFLOW", ret, errno);

	errno = 0;
	ret = __proc_info(2, 0x7ffffff0, PROC_PIDPATHINFO, 0, path, sizeof(path));
	check(ret == -1 && errno == ESRCH, "no such process fails with ESRCH", ret, errno);

	return failures != 0;
}
