// Copyright (C) 2027 Lubos Dolezel
// fstat() of a POSIX shared memory object: programs use it to tell shared memory from a file before they map a
// descriptor that another process sent.
// QUIRK: st_mode has the permission bits without a file type, and the length is in whole pages once ftruncate() has set
// it. Expected results observed black-box on macOS 27.3 (arm64) and 26.7.3 (x86_64).
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern int fileport_makeport(int fd, unsigned int* port);
extern int fileport_makefd(unsigned int port);

static int failures;

#define CHECK(cond)                                                                         \
	do {                                                                                    \
		if (!(cond)) {                                                                      \
			printf("FAIL line %d: %s (errno %d)\n", __LINE__, #cond, errno);                \
			failures++;                                                                     \
		}                                                                                   \
	} while (0)

static void check_object(const char* what, int fd, off_t size)
{
	struct stat st;
	memset(&st, 0x55, sizeof(st));
	if (fstat(fd, &st) != 0) {
		printf("FAIL %s: fstat errno %d\n", what, errno);
		failures++;
		return;
	}
	if (st.st_mode != 0600 || st.st_size != size || st.st_uid != geteuid() || st.st_nlink != 0 || st.st_ino != 0
		|| st.st_dev != 0) {
		printf("FAIL %s: mode %o size %lld (want %lld) uid %d links %d inode %llu device %d\n", what, st.st_mode,
			(long long) st.st_size, (long long) size, (int) st.st_uid, (int) st.st_nlink,
			(unsigned long long) st.st_ino, (int) st.st_dev);
		failures++;
	}
}

int main(void)
{
	const off_t page = getpagesize();
	char name[32], path[] = "/tmp/posix-shm-fstat.XXXXXX";
	struct stat st;
	unsigned int port = 0;
	int status;

	snprintf(name, sizeof(name), "/shm-fstat-%d", (int) getpid());
	int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
	CHECK(fd >= 0);
	check_object("new object", fd, 0);

	CHECK(ftruncate(fd, page + 1) == 0);
	check_object("object with a length", fd, 2 * page);

	// the whole rounded length can be used
	char* memory = mmap(NULL, 2 * page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	CHECK(memory != MAP_FAILED);
	if (memory != MAP_FAILED)
		memory[2 * page - 1] = 'x';

	int read_only = shm_open(name, O_RDONLY, 0);
	CHECK(read_only >= 0);
	check_object("read-only descriptor", read_only, 2 * page);
	CHECK(shm_unlink(name) == 0);
	check_object("unlinked object", read_only, 2 * page);

	CHECK(fileport_makeport(read_only, &port) == 0);
	int received = fileport_makefd(port);
	CHECK(received >= 0);
	check_object("descriptor from a file port", received, 2 * page);
	char* view = mmap(NULL, 2 * page, PROT_READ, MAP_SHARED, received, 0);
	CHECK(view != MAP_FAILED && view[2 * page - 1] == 'x');

	pid_t child = fork();
	if (child == 0) {
		failures = 0;
		check_object("inherited descriptor", fd, 2 * page);
		_exit(failures != 0);
	}
	CHECK(waitpid(child, &status, 0) == child && status == 0);

	// a file stays a file, with the sticky bit too, and keeps its exact length
	int file = mkstemp(path);
	CHECK(file >= 0);
	unlink(path);
	CHECK(ftruncate(file, page + 1) == 0);
	CHECK(fstat(file, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == page + 1 && st.st_ino != 0);
	if (fchmod(file, 01600) == 0)
		CHECK(fstat(file, &st) == 0 && S_ISREG(st.st_mode));

	if (!failures)
		printf("PASS\n");
	return failures != 0;
}
