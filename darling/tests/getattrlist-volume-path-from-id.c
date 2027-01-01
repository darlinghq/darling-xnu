// Copyright (C) 2026 Lubos Dolezel
// getattrlist(2) ATTR_VOL_CAPABILITIES reports VOL_CAP_FMT_PATH_FROM_ID (sys/attr.h: the volume can give the path of an
// object from its object ID), set and valid, and what the bit promises holds: fsgetpath(2) turns the volume ID and file
// ID that getattrlist reports for a new file back into that file's path. Both the volume of "/" and that of the
// directory given as the first argument (default /tmp) are tested.
// The program also passes on macOS 26.7.3, where APFS volumes report the bit.
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/fsgetpath.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL: %s (line %d, errno %d)\n", #c, __LINE__, errno); failures++; } } while (0)

static void check_capability(const char* path)
{
	struct { uint32_t length; vol_capabilities_attr_t caps; } __attribute__((packed)) reply;
	struct attrlist list;
	memset(&list, 0, sizeof list);
	list.bitmapcount = ATTR_BIT_MAP_COUNT;
	list.volattr = ATTR_VOL_INFO | ATTR_VOL_CAPABILITIES;
	memset(&reply, 0, sizeof reply);
	CHECK(getattrlist(path, &list, &reply, sizeof reply, 0) == 0);
	CHECK(reply.length == sizeof reply);
	CHECK(reply.caps.valid[VOL_CAPABILITIES_FORMAT] & VOL_CAP_FMT_PATH_FROM_ID);
	CHECK(reply.caps.capabilities[VOL_CAPABILITIES_FORMAT] & VOL_CAP_FMT_PATH_FROM_ID);
}

int main(int argc, char** argv)
{
	const char* base = argc > 1 ? argv[1] : "/tmp";
	char dir[PATH_MAX], file[PATH_MAX], real[PATH_MAX], found[PATH_MAX];

	check_capability("/");

	snprintf(dir, sizeof dir, "%s/path-from-id-XXXXXX", base);
	CHECK(mkdtemp(dir) != NULL);
	snprintf(file, sizeof file, "%s/object", dir);
	int fd = open(file, O_CREAT | O_EXCL | O_WRONLY, 0644);
	CHECK(fd >= 0);
	close(fd);
	check_capability(dir);

	struct { uint32_t length; fsid_t fsid; uint64_t fileid; } __attribute__((packed)) ids;
	struct attrlist list;
	memset(&list, 0, sizeof list);
	list.bitmapcount = ATTR_BIT_MAP_COUNT;
	list.commonattr = ATTR_CMN_FSID | ATTR_CMN_FILEID;
	memset(&ids, 0, sizeof ids);
	CHECK(getattrlist(file, &list, &ids, sizeof ids, 0) == 0);
	CHECK(ids.length == sizeof ids);

	// fsgetpath() returns the length of the path, the NUL included
	memset(found, 0, sizeof found);
	fsid_t fsid = ids.fsid;
	ssize_t length = fsgetpath(found, sizeof found, &fsid, ids.fileid);
	CHECK(length > 0);
	CHECK(realpath(file, real) != NULL);
	if (length > 0)
		CHECK(strcmp(found, real) == 0);

	unlink(file);
	rmdir(dir);
	printf("%s\n", failures ? "FAILED" : "PASS");
	return failures != 0;
}
