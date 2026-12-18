/* Darwin guest regression. Run as an ordinary user with a writable /tmp.
 * XNU fdt_fork promotes the caller's cwd to the child's process cwd.
 * https://github.com/apple-oss-distributions/xnu/blob/main/bsd/kern/kern_descrip.c#L851-L859
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern int pthread_chdir_np(const char *);
extern int pthread_fchdir_np(int);

static int same_directory(const struct stat *expected)
{
	struct stat actual;
	return stat(".", &actual) == 0 && actual.st_dev == expected->st_dev &&
		actual.st_ino == expected->st_ino;
}

int main(void)
{
	char path[] = "/tmp/darling-fork-cwd.XXXXXX";
	struct stat process_dir, thread_dir;
	if (!mkdtemp(path)) {
		perror("mkdtemp");
		return 1;
	}
	int result = 1;
	if (stat(path, &thread_dir) || stat(".", &process_dir) ||
		pthread_chdir_np(path))
		goto out;
	if (!same_directory(&thread_dir))
		goto reset;
	pid_t child = fork();
	if (child == 0) {
		if (!same_directory(&thread_dir))
			_exit(2);
		/* Do not clear the override here. A stale override masks chdir. */
		if (chdir("/") || stat("/", &process_dir) || !same_directory(&process_dir))
			_exit(3);
		_exit(0);
	}
	if (child > 0) {
		int status;
		pid_t waited;
		do {
			waited = waitpid(child, &status, 0);
		} while (waited < 0 && errno == EINTR);
		if (waited == child && WIFEXITED(status)) {
			printf("fork cwd child status=%d\n", WEXITSTATUS(status));
			if (WEXITSTATUS(status) == 0 && same_directory(&thread_dir))
				result = 0;
		}
	}
reset:
	if (pthread_fchdir_np(-1) || !same_directory(&process_dir))
		result = 1;
out:
	if (rmdir(path))
		result = 1;
	printf("%s: fork inherits the caller directory without retaining its override\n",
		result ? "FAIL" : "PASS");
	return result;
}
