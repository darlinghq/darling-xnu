/* Darwin guest test. Run as an ordinary user with a writable /tmp. */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

extern int pthread_fchdir_np(int);

static int same_directory(const struct stat *expected)
{
	struct stat actual;
	return stat(".", &actual) == 0 && actual.st_dev == expected->st_dev &&
		actual.st_ino == expected->st_ino;
}

static int rejected(int fd, int expected, const struct stat *directory)
{
	errno = 0;
	int result = pthread_fchdir_np(fd);
	int error = errno;
	int preserved = same_directory(directory);
	printf("thread cwd result=%d errno=%d expected=%d preserved=%d\n",
		result, error, expected, preserved);
	return result == -1 && error == expected && preserved;
}

int main(void)
{
	char path[] = "/tmp/darling-thread-cwd.XXXXXX";
	struct stat original, selected;
	if (stat(".", &original) || !mkdtemp(path))
		return 1;
	int directory = open(path, O_RDONLY | O_DIRECTORY);
	int ok = 0;
	if (directory >= 0 && fstat(directory, &selected) == 0 &&
		pthread_fchdir_np(directory) == 0) {
		ok = same_directory(&selected);
		ok &= rejected(-2, EBADF, &selected);
		ok &= pthread_fchdir_np(-1) == 0 && same_directory(&original);
	}
	if (directory >= 0)
		ok &= close(directory) == 0;
	ok &= rmdir(path) == 0;
	printf("%s: thread cwd replacement and reset\n", ok ? "PASS" : "FAIL");
	return ok ? 0 : 1;
}
