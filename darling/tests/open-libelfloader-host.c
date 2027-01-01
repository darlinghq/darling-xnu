// Host test of _open_for_libelfloader(): a relative path is opened from the thread's working directory. Build and run
// with run-open-libelfloader-host.sh.
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <errno.h>

long _open_for_libelfloader(const char* path, int flags, unsigned int mode);

static int wd = -1;
int get_perthread_wd(void) { return wd; }

long linux_syscall(long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	long r = syscall(nr, a1, a2, a3, a4, a5, a6);
	return r == -1 ? -errno : r;
}

int main(void)
{
	const char* tmp = getenv("TMPDIR");
	char dir[500];
	snprintf(dir, sizeof(dir), "%s/libelfloader-XXXXXX", tmp ? tmp : "/tmp");
	if (!mkdtemp(dir) || (wd = open(dir, O_RDONLY | O_DIRECTORY)) < 0 ||
		close(openat(wd, "file", O_CREAT | O_WRONLY, 0644)) || chdir("/"))
	{
		perror("setup");
		return 2;
	}
	long fd = _open_for_libelfloader("file", 0 /* O_RDONLY */, 0);
	unlinkat(wd, "file", 0);
	rmdir(dir);
	if (fd < 0)
	{
		printf("FAIL relative open: %ld\n", fd);
		return 1;
	}
	printf("PASS libelfloader open\n");
	return 0;
}
