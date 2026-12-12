/* Copyright (C) 2026 Lubos Dolezel */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static int check(int dir, int flags, int expected_error)
{
	errno = 0;
	int result = faccessat(dir, "dangling", F_OK, flags);
	int error = errno;
	if (result == (expected_error ? -1 : 0) && error == expected_error)
		return 0;

	fprintf(stderr, "faccessat flags %#x returned %d (errno %d), expected errno %d\n",
	    flags, result, error, expected_error);
	return 1;
}

int main(void)
{
	char path[] = "/tmp/darling-faccessat.XXXXXX";
	if (!mkdtemp(path)) {
		perror("mkdtemp");
		return 1;
	}

	int dir = open(path, O_RDONLY | O_DIRECTORY);
	if (dir < 0 || symlinkat("missing", dir, "dangling") < 0) {
		perror("prepare dangling symlink");
		if (dir >= 0)
			close(dir);
		rmdir(path);
		return 1;
	}

	int failed = check(dir, 0, ENOENT);
	failed |= check(dir, AT_SYMLINK_NOFOLLOW, 0);
	failed |= check(dir, AT_EACCESS | AT_SYMLINK_NOFOLLOW, 0);
	failed |= check(dir, AT_SYMLINK_FOLLOW, EINVAL);
	failed |= check(dir, 0x40000000, EINVAL);

	unlinkat(dir, "dangling", 0);
	close(dir);
	rmdir(path);
	if (!failed)
		puts("PASS: faccessat follows only when requested and rejects unsupported flags");
	return failed;
}
