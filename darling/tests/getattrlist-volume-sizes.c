// getattrlist(2): the volume size attributes SIZE, SPACEFREE, SPACEAVAIL, SPACEUSED, MINALLOCATION and IOBLOCKSIZE, which
// were refused with ENOTSUP when the caller did not ask for ATTR_CMN_RETURNED_ATTRS. The expected values follow
// getattrlist(2) and <sys/attr.h>; each is compared with what statfs(2) reports for the same volume. An optional first
// argument is the directory whose volume is tested.
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;

#define CHECK(cond) do { \
	if (!(cond)) { \
		printf("FAIL %d: %s (errno %d)\n", __LINE__, #cond, errno); \
		failures++; \
	} \
} while (0)

static struct attrlist request(attrgroup_t common, attrgroup_t vol, attrgroup_t dir, attrgroup_t file)
{
	struct attrlist list;

	memset(&list, 0, sizeof(list));
	list.bitmapcount = ATTR_BIT_MAP_COUNT;
	list.commonattr = common;
	list.volattr = vol;
	list.dirattr = dir;
	list.fileattr = file;
	return list;
}

// getattrlist(2) packs the attributes in the order it describes them, which puts SPACEUSED right after SPACEAVAIL
// although its bit is higher (observed on macOS 26.7.3)
#pragma pack(push, 4)
struct volume_reply {
	uint32_t length;
	uint64_t size;
	uint64_t spacefree;
	uint64_t spaceavail;
	uint64_t spaceused;
	uint64_t minallocation;
	uint32_t ioblocksize;
};
#pragma pack(pop)

static int in_range(uint64_t value, uint64_t a, uint64_t b)
{
	return a < b ? value >= a && value <= b : value >= b && value <= a;
}

static void test_volume(const char* path)
{
	struct statfs fs, after;
	struct attrlist list = request(0, ATTR_VOL_INFO | ATTR_VOL_SIZE | ATTR_VOL_SPACEFREE | ATTR_VOL_SPACEAVAIL |
		ATTR_VOL_MINALLOCATION | ATTR_VOL_IOBLOCKSIZE | ATTR_VOL_SPACEUSED, 0, 0);
	struct volume_reply reply;

	printf("  volume %s\n", path);
	CHECK(statfs(path, &fs) == 0);
	memset(&reply, 0, sizeof(reply));
	CHECK(getattrlist(path, &list, &reply, sizeof(reply), 0) == 0);
	CHECK(statfs(path, &after) == 0);
	CHECK(reply.length == sizeof(reply));
	CHECK(reply.size == (uint64_t) fs.f_blocks * fs.f_bsize);
	CHECK(reply.minallocation == fs.f_bsize);
	CHECK(reply.ioblocksize == (uint32_t) fs.f_iosize);
	// the free space moves while the test runs: each value lies between statfs taken before and after the call
	CHECK(in_range(reply.spacefree, (uint64_t) fs.f_bfree * fs.f_bsize, (uint64_t) after.f_bfree * after.f_bsize));
	CHECK(in_range(reply.spaceavail, (uint64_t) fs.f_bavail * fs.f_bsize, (uint64_t) after.f_bavail * after.f_bsize));
	CHECK(reply.spacefree <= reply.size);
	CHECK(reply.spaceavail <= reply.spacefree);
	// what the volume itself uses cannot exceed what is not free (APFS volumes share their container's free space, so
	// on macOS it can be less)
	CHECK(reply.spaceused <= reply.size - reply.spacefree);
	CHECK(reply.spaceused > 0);
}

// What is still not answered stays ENOTSUP when ATTR_CMN_RETURNED_ATTRS is not asked for.
static void test_still_unsupported(const char* path)
{
	char buffer[256];
	struct attrlist filecount = request(0, ATTR_VOL_INFO | ATTR_VOL_FILECOUNT, 0, 0);

	errno = 0;
	CHECK(getattrlist(path, &filecount, buffer, sizeof(buffer), 0) == -1 && errno == ENOTSUP);
}

int main(int argc, char** argv)
{
	const char* dir = argc > 1 ? argv[1] : "/tmp";

	printf("test_volume\n");
	test_volume(dir);
	test_volume("/");
	printf("test_still_unsupported\n");
	test_still_unsupported(dir);
	if (failures) {
		printf("%d check(s) failed\n", failures);
		return 1;
	}
	printf("PASS: getattrlist volume size attributes\n");
	return 0;
}
