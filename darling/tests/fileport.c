// fileport_makeport() and fileport_makefd(): a Mach send right that stands for an open file description.
// The expectations follow bsd/kern/kern_descrip.c in this tree (sys_fileport_makefd and its header comment):
//  - makeport on a descriptor that is not open fails with EBADF
//  - makefd on a name that is not a fileport (the task port) fails with EINVAL
//  - makefd returns a new descriptor on the same open file description, closed on exec (UF_EXCLOSE)
//  - the port keeps the file description open after every descriptor was closed, and can be turned into
//    descriptors more than once
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

extern int fileport_makeport(int fd, mach_port_t *port);
extern int fileport_makefd(mach_port_t port);

static int failures;

#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s (errno %d)\n", msg, errno); failures++; } } while (0)

static int read_exact(int fd, char *buf, size_t n)
{
	size_t got = 0;

	while (got < n) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		// a write that went to the wrong file must fail the test, not hang it
		if (poll(&pfd, 1, 5000) != 1)
			return -1;
		ssize_t r = read(fd, buf + got, n - got);
		if (r <= 0)
			return -1;
		got += r;
	}
	return 0;
}

static void in_process(void)
{
	int p[2];
	mach_port_t port = MACH_PORT_NULL, bad = MACH_PORT_NULL;
	char buf[8] = { 0 };
	int fd, fd2;

	if (pipe(p) != 0) {
		CHECK(0, "pipe");
		return;
	}

	errno = 0;
	CHECK(fileport_makeport(-1, &bad) == -1 && errno == EBADF, "makeport on a closed descriptor fails with EBADF");
	errno = 0;
	CHECK(fileport_makefd(mach_task_self()) == -1 && errno == EINVAL, "makefd on the task port fails with EINVAL");
	errno = 0;
	CHECK(fileport_makefd(MACH_PORT_NULL) == -1 && errno == EINVAL, "makefd on MACH_PORT_NULL fails with EINVAL");

	CHECK(fileport_makeport(p[1], &port) == 0 && port != MACH_PORT_NULL, "makeport on the write end of a pipe");

	fd = fileport_makefd(port);
	CHECK(fd >= 0 && fd != p[1], "makefd returns a new descriptor");
	if (fd >= 0) {
		int flags = fcntl(fd, F_GETFD);
		CHECK(flags >= 0 && (flags & FD_CLOEXEC), "the descriptor from makefd is closed on exec");
		CHECK(write(fd, "ab", 2) == 2, "write through the descriptor from makefd");
		CHECK(read_exact(p[0], buf, 2) == 0 && memcmp(buf, "ab", 2) == 0, "the pipe's read end gets what was written through the port");
	}

	// the port holds the open file: it outlives every descriptor
	close(p[1]);
	if (fd >= 0)
		close(fd);
	fd2 = fileport_makefd(port);
	CHECK(fd2 >= 0, "makefd after every descriptor was closed");
	if (fd2 >= 0) {
		CHECK(write(fd2, "cd", 2) == 2, "write through a second descriptor from the same port");
		CHECK(read_exact(p[0], buf, 2) == 0 && memcmp(buf, "cd", 2) == 0, "second write arrives");
		close(fd2);
	}
	CHECK(mach_port_deallocate(mach_task_self(), port) == KERN_SUCCESS, "deallocate the fileport");
	close(p[0]);
}

int main(void)
{
	in_process();
	if (failures == 0)
		printf("PASS fileport\n");
	return failures != 0;
}
