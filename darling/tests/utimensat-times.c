// utimensat(2), futimens(2) and lutimes(3) set the access and modification times, which libc hands to setattrlist():
// only one, both, UTIME_OMIT and UTIME_NOW, on a file, through a descriptor and on a symbolic link.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#define ATIM(st) ((st).st_atimespec)
#define MTIM(st) ((st).st_mtimespec)
#else
#define ATIM(st) ((st).st_atim)
#define MTIM(st) ((st).st_mtim)
#endif

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s (errno %d)\n", __LINE__, #c, errno); failures++; } } while (0)

static int is(struct timespec t, long sec, long nsec)
{
	return t.tv_sec == sec && t.tv_nsec == nsec;
}

int main(void)
{
	char dir[] = "/tmp/utimensat-times.XXXXXX", file[64], link[64];
	if (!mkdtemp(dir)) {
		perror("mkdtemp");
		return 1;
	}
	snprintf(file, sizeof(file), "%s/file", dir);
	snprintf(link, sizeof(link), "%s/link", dir);
	int fd = open(file, O_CREAT | O_RDWR, 0600);
	CHECK(fd >= 0);
	CHECK(symlink("file", link) == 0);
	struct stat st;

	struct timespec both[2] = { { 1000000001, 111111111 }, { 1000000002, 222222222 } };
	CHECK(utimensat(AT_FDCWD, file, both, 0) == 0);
	CHECK(stat(file, &st) == 0 && is(ATIM(st), 1000000001, 111111111) && is(MTIM(st), 1000000002, 222222222));

	struct timespec onlyModification[2] = { { 0, UTIME_OMIT }, { 1100000000, 333333333 } };
	CHECK(utimensat(AT_FDCWD, file, onlyModification, 0) == 0);
	CHECK(stat(file, &st) == 0 && is(ATIM(st), 1000000001, 111111111) && is(MTIM(st), 1100000000, 333333333));

	struct timespec onlyAccess[2] = { { 1200000000, 444444444 }, { 0, UTIME_OMIT } };
	CHECK(utimensat(AT_FDCWD, file, onlyAccess, 0) == 0);
	CHECK(stat(file, &st) == 0 && is(ATIM(st), 1200000000, 444444444) && is(MTIM(st), 1100000000, 333333333));

	struct timespec neither[2] = { { 0, UTIME_OMIT }, { 0, UTIME_OMIT } };
	CHECK(utimensat(AT_FDCWD, file, neither, 0) == 0);
	CHECK(stat(file, &st) == 0 && is(ATIM(st), 1200000000, 444444444) && is(MTIM(st), 1100000000, 333333333));

	// the file system's clock can lag time() by a tick
	time_t before = time(NULL) - 1;
	struct timespec now[2] = { { 0, UTIME_NOW }, { 0, UTIME_NOW } };
	CHECK(utimensat(AT_FDCWD, file, now, 0) == 0);
	CHECK(stat(file, &st) == 0 && ATIM(st).tv_sec >= before && MTIM(st).tv_sec >= before &&
		MTIM(st).tv_sec <= time(NULL) + 1);

	CHECK(futimens(fd, both) == 0);
	CHECK(fstat(fd, &st) == 0 && is(ATIM(st), 1000000001, 111111111) && is(MTIM(st), 1000000002, 222222222));

	// the link's own times change, not its target's
	struct timeval linkTimes[2] = { { 1300000000, 5 }, { 1400000000, 6 } };
	CHECK(lutimes(link, linkTimes) == 0);
	CHECK(lstat(link, &st) == 0 && is(ATIM(st), 1300000000, 5000) && is(MTIM(st), 1400000000, 6000));
	CHECK(stat(file, &st) == 0 && is(MTIM(st), 1000000002, 222222222));

	close(fd);
	unlink(link);
	unlink(file);
	rmdir(dir);
	if (failures)
		return 1;
	puts("PASS");
	return 0;
}
