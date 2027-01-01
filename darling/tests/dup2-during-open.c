// Copyright (C) 2026 Lubos Dolezel
//
// dup2(2) onto a descriptor number that another thread's open(2) has taken but not finished: the open waits for a FIFO's
// writer. dup2() has no error for that, so it must succeed. (Linux reports EBUSY, which is not in dup2(2) of macOS.)
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static char fifo[128];
static int opened = -2;

static void* reader(void* unused)
{
	opened = open(fifo, O_RDONLY);
	return unused;
}

static void* writer(void* unused)
{
	usleep(300000);
	int fd = open(fifo, O_WRONLY);
	usleep(300000);
	close(fd);
	return unused;
}

int main(void)
{
	pthread_t threads[2];
	struct stat a, b;
	int failed = 0;

	alarm(20);
	snprintf(fifo, sizeof(fifo), "/tmp/dup2-opening.%d", getpid());
	int null = open("/dev/null", O_RDWR);
	int number = dup(null); // the lowest free number, which the reader's open() gets
	close(number);
	if (null < 0 || mkfifo(fifo, 0600) != 0 || pthread_create(&threads[0], NULL, reader, NULL) != 0)
		return 2;
	usleep(100000);
	pthread_create(&threads[1], NULL, writer, NULL);
	errno = 0;
	int result = dup2(null, number);
	int error = errno;
	if (result != number) {
		printf("FAIL: dup2 returned %d, errno %d\n", result, error);
		failed = 1;
	}
	pthread_join(threads[0], NULL);
	pthread_join(threads[1], NULL);
	if (!failed && (fstat(null, &a) != 0 || fstat(number, &b) != 0 || a.st_rdev != b.st_rdev || a.st_ino != b.st_ino)) {
		printf("FAIL: the descriptor is not the copy\n");
		failed = 1;
	}
	unlink(fifo);
	printf("open returned %d, number %d\n%s\n", opened, number, failed ? "FAILED" : "PASSED");
	return failed;
}
