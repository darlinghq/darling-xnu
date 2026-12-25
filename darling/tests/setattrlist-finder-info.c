// Copyright (C) 2026 Lubos Dolezel
// setattrlist(ATTR_CMN_FNDRINFO): Finder info set on files and directories, read back with getattrlist and as the
// com.apple.FinderInfo extended attribute; all-zero Finder info removes the attribute. See setattrlist-finder-info.md.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s (errno %d)\n", __LINE__, #c, errno); failures++; } } while (0)

static int setInfo(const char* path, int fd, const unsigned char* info, size_t size)
{
	struct attrlist list = { ATTR_BIT_MAP_COUNT, 0, ATTR_CMN_FNDRINFO };
	return path ? setattrlist(path, &list, (void*) info, size, 0) : fsetattrlist(fd, &list, (void*) info, size, 0);
}

static int getInfo(const char* path, unsigned char* info)
{
	struct { uint32_t length; unsigned char info[32]; } __attribute__((packed)) buffer;
	struct attrlist list = { ATTR_BIT_MAP_COUNT, 0, ATTR_CMN_FNDRINFO };
	if (getattrlist(path, &list, &buffer, sizeof(buffer), 0) != 0)
		return -1;
	memcpy(info, buffer.info, 32);
	return 0;
}

static void check(const char* path, int isDir)
{
	unsigned char info[36] = { 'T', 'E', 'X', 'T', 't', 't', 'x', 't', 0x40, 0 }, read[32], xattr[64];
	if (isDir)
		memcpy(info, (const unsigned char[]) { 0, 0, 0, 0, 0, 0, 0, 0, 0x40, 0x00, 0, 5, 0, 6 }, 14);
	// a buffer longer than the value is fine
	CHECK(setInfo(path, -1, info, sizeof(info)) == 0);
	CHECK(getInfo(path, read) == 0 && memcmp(read, info, 32) == 0);
	CHECK(getxattr(path, XATTR_FINDERINFO_NAME, xattr, sizeof(xattr), 0, 0) == 32 && memcmp(xattr, info, 32) == 0);

	// through a descriptor
	info[9] = 0x10;
	int fd = open(path, O_RDONLY);
	CHECK(fd >= 0 && setInfo(NULL, fd, info, 32) == 0);
	close(fd);
	CHECK(getInfo(path, read) == 0 && memcmp(read, info, 32) == 0);

	// a buffer too short for the value
	errno = 0;
	CHECK(setInfo(path, -1, info, 16) == -1 && errno == EINVAL);

	// all zeros removes the attribute
	unsigned char zero[32] = { 0 };
	CHECK(setInfo(path, -1, zero, 32) == 0);
	errno = 0;
	CHECK(getxattr(path, XATTR_FINDERINFO_NAME, xattr, sizeof(xattr), 0, 0) == -1 && errno == ENOATTR);
	CHECK(getInfo(path, read) == 0 && memcmp(read, zero, 32) == 0);
	// and setting zeros again, with no attribute there, still succeeds
	CHECK(setInfo(path, -1, zero, 32) == 0);

	// Finder info comes before the access mask in the buffer
	struct { unsigned char info[32]; uint32_t mode; } __attribute__((packed)) both;
	memcpy(both.info, info, 32);
	both.mode = isDir ? 0750 : 0640;
	struct attrlist list = { ATTR_BIT_MAP_COUNT, 0, ATTR_CMN_FNDRINFO | ATTR_CMN_ACCESSMASK };
	CHECK(setattrlist(path, &list, &both, sizeof(both), 0) == 0);
	struct stat st;
	CHECK(stat(path, &st) == 0 && (st.st_mode & 07777) == both.mode);
	CHECK(getInfo(path, read) == 0 && memcmp(read, info, 32) == 0);
}

int main(void)
{
	char dir[] = "/tmp/fndrinfo.XXXXXX", file[64], sub[64];
	if (!mkdtemp(dir)) {
		perror("mkdtemp");
		return 1;
	}
	snprintf(file, sizeof(file), "%s/file", dir);
	snprintf(sub, sizeof(sub), "%s/folder", dir);
	close(open(file, O_CREAT | O_WRONLY, 0644));
	mkdir(sub, 0755);

	check(file, 0);
	check(sub, 1);

	removexattr(file, XATTR_FINDERINFO_NAME, 0);
	removexattr(sub, XATTR_FINDERINFO_NAME, 0);
	unlink(file);
	rmdir(sub);
	rmdir(dir);
	if (failures)
		return 1;
	printf("PASS\n");
	return 0;
}
