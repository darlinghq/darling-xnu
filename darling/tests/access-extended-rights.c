// Copyright (C) 2027 Lubos Dolezel
// access() and faccessat() accept the extended rights of <sys/unistd.h> (_READ_OK and the others), as on macOS
// (black-box observation on macOS 26.7.3). Run as a normal user. Prints PASS and exits 0.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;

static void check(int line, const char* path, int mode, int expected_error)
{
	errno = 0;
	const int result = access(path, mode);
	const int error = result == 0 ? 0 : errno;
	if (error != expected_error)
	{
		printf("FAIL line %d: access(%s, %#x) gave errno %d, expected %d\n", line, path, mode, error, expected_error);
		failures++;
	}
}
#define CHECK(...) check(__LINE__, __VA_ARGS__)

static void make(const char* name, mode_t mode)
{
	close(open(name, O_WRONLY | O_CREAT, 0600));
	chmod(name, mode);
}

int main(void)
{
	char directory[] = "/tmp/darling-access.XXXXXX";
	if (mkdtemp(directory) == NULL || chdir(directory) != 0)
	{
		perror("setup");
		return 1;
	}
	make("rw", 0600);
	make("ro", 0400);
	make("wo", 0200);
	mkdir("d", 0700);

	CHECK("d", _READ_OK | _WRITE_OK, 0);
	CHECK("rw", _READ_OK, 0);
	CHECK("rw", _WRITE_OK, 0);
	CHECK("rw", _APPEND_OK, 0);
	CHECK("rw", _EXECUTE_OK, EACCES);
	CHECK("ro", _READ_OK, 0);
	CHECK("ro", _WRITE_OK, EACCES);
	CHECK("ro", _READ_OK | _WRITE_OK, EACCES);
	CHECK("ro", _DELETE_OK, 0);
	CHECK("wo", _READ_OK, EACCES);
	CHECK("wo", _REXT_OK, EACCES);
	CHECK("missing", _READ_OK, ENOENT);
	// the POSIX bits beside extended rights are ignored
	CHECK("ro", _READ_OK | W_OK, 0);
	CHECK("ro", R_OK | _WRITE_OK, EACCES);
	// other bits are ignored
	CHECK("rw", 8, 0);
	CHECK("ro", _READ_OK | (1 << 22), 0);
	if (faccessat(AT_FDCWD, "rw", _READ_OK | _WRITE_OK, AT_EACCESS) != 0)
	{
		perror("FAIL faccessat");
		failures++;
	}

	unlink("rw");
	unlink("ro");
	unlink("wo");
	rmdir("d");
	chdir("/");
	rmdir(directory);
	if (failures != 0)
		return 1;
	puts("PASS");
	return 0;
}
