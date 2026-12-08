// getattrlist(2) and fgetattrlist(2): the file size attributes TOTALSIZE, ALLOCSIZE and IOBLOCKSIZE, which were refused
// with ENOTSUP when the caller did not ask for ATTR_CMN_RETURNED_ATTRS (DATALENGTH, DATAALLOCSIZE and RSRCLENGTH are
// checked with them). The expected values follow getattrlist(2) and <sys/attr.h>; each is compared with what stat(2)
// reports for the same file. An optional first argument is the directory to test in.
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

static int failures;
static int resource_fork_tested;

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

#pragma pack(push, 4)
struct file_sizes_reply {
	uint32_t length;
	uint64_t totalsize;
	uint64_t allocsize;
	uint32_t ioblocksize;
	uint64_t datalength;
	uint64_t dataallocsize;
	uint64_t rsrclength;
};
#pragma pack(pop)

static void test_file_sizes(const char* file, int with_rsrc)
{
	struct stat st;
	struct attrlist list = request(0, 0, 0, ATTR_FILE_TOTALSIZE | ATTR_FILE_ALLOCSIZE | ATTR_FILE_IOBLOCKSIZE |
		ATTR_FILE_DATALENGTH | ATTR_FILE_DATAALLOCSIZE | ATTR_FILE_RSRCLENGTH);
	struct file_sizes_reply reply;
	int fd;

	printf("  file sizes %s\n", with_rsrc ? "with a resource fork" : "data fork only");
	CHECK(stat(file, &st) == 0);
	memset(&reply, 0, sizeof(reply));
	CHECK(getattrlist(file, &list, &reply, sizeof(reply), 0) == 0);
	CHECK(reply.length == sizeof(reply));
	CHECK(reply.datalength == (uint64_t) st.st_size);
	CHECK(reply.dataallocsize == (uint64_t) st.st_blocks * 512);
	CHECK(reply.allocsize == (uint64_t) st.st_blocks * 512);
	CHECK(reply.ioblocksize == (uint32_t) st.st_blksize);
	// the total size is the size of all the forks
	CHECK(reply.totalsize == reply.datalength + reply.rsrclength);
	if (with_rsrc)
		CHECK(reply.rsrclength == 10);

	fd = open(file, O_RDONLY);
	CHECK(fd >= 0);
	{
		struct file_sizes_reply fdreply;

		memset(&fdreply, 0, sizeof(fdreply));
		CHECK(fgetattrlist(fd, &list, &fdreply, sizeof(fdreply), 0) == 0);
		CHECK(memcmp(&fdreply, &reply, sizeof(reply)) == 0);
	}
	close(fd);
}

// What is still not answered stays ENOTSUP when ATTR_CMN_RETURNED_ATTRS is not asked for.
static void test_still_unsupported(const char* file)
{
	char buffer[256];
	struct attrlist forks = request(0, 0, 0, ATTR_FILE_FORKCOUNT);

	errno = 0;
	CHECK(getattrlist(file, &forks, buffer, sizeof(buffer), 0) == -1 && errno == ENOTSUP);
}

int main(int argc, char** argv)
{
	char base[512], file[700], rsrc_file[700];
	char data[5000];
	int fd;

	snprintf(base, sizeof(base), "%s/getattrlist-sizes-XXXXXX", argc > 1 ? argv[1] : "/tmp");
	if (mkdtemp(base) == NULL) {
		printf("FAIL: mkdtemp %s (errno %d)\n", base, errno);
		return 1;
	}
	snprintf(file, sizeof(file), "%s/file", base);
	snprintf(rsrc_file, sizeof(rsrc_file), "%s/rsrc", base);
	memset(data, 'x', sizeof(data));
	fd = open(file, O_CREAT | O_WRONLY | O_TRUNC, 0644);
	CHECK(fd >= 0 && write(fd, data, sizeof(data)) == (ssize_t) sizeof(data));
	close(fd);

	printf("test_file_sizes\n");
	test_file_sizes(file, 0);
	fd = open(rsrc_file, O_CREAT | O_WRONLY | O_TRUNC, 0644);
	CHECK(fd >= 0 && write(fd, data, 100) == 100);
	close(fd);
	if (setxattr(rsrc_file, XATTR_RESOURCEFORK_NAME, "0123456789", 10, 0, 0) == 0) {
		test_file_sizes(rsrc_file, 1);
		resource_fork_tested = 1;
	} else
		printf("SKIP: the file system keeps no resource fork (errno %d)\n", errno);
	printf("test_still_unsupported\n");
	test_still_unsupported(file);

	{
		char command[1300];

		snprintf(command, sizeof(command), "rm -rf %s", base);
		if (system(command) != 0)
			CHECK(!"cleanup");
	}
	if (failures) {
		printf("%d check(s) failed\n", failures);
		return 1;
	}
	printf(resource_fork_tested ? "PASS: getattrlist file size attributes\n" :
		"PASS: getattrlist file size attributes (the resource fork was not tested)\n");
	return 0;
}
