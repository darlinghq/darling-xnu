// getattrlist(2) and fgetattrlist(2): the common attributes that were refused with ENOTSUP when the caller did not ask
// for ATTR_CMN_RETURNED_ATTRS: OBJID, PARENTID, BKUPTIME, ADDEDTIME and DATA_PROTECT_FLAGS (FSID, CRTIME, CHGTIME and
// FILEID are checked with them). The expected values follow getattrlist(2) and <sys/attr.h>; each is compared with what
// stat(2) reports for the same object. An optional first argument is the directory to test in.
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

#pragma pack(push, 4)
struct ids_body {
	fsid_t fsid;
	fsobj_id_t objid;
	struct timespec crtime;
	struct timespec chgtime;
	struct timespec bkuptime;
	uint64_t fileid;
	uint64_t parentid;
	struct timespec addedtime;
	uint32_t protect;
};

struct ids_reply {
	uint32_t length;
	struct ids_body body;
};

struct parent_reply {
	uint32_t length;
	uint64_t parentid;
};

struct ids_returned_reply {
	uint32_t length;
	attribute_set_t returned;
	struct ids_body body;
};

struct returned_reply {
	uint32_t length;
	attribute_set_t returned;
	uint8_t rest[256];
};
#pragma pack(pop)

static const attrgroup_t ids_attrs[] = {
	ATTR_CMN_FSID, ATTR_CMN_OBJID, ATTR_CMN_CRTIME, ATTR_CMN_CHGTIME, ATTR_CMN_BKUPTIME,
	ATTR_CMN_FILEID, ATTR_CMN_PARENTID, ATTR_CMN_ADDEDTIME, ATTR_CMN_DATA_PROTECT_FLAGS,
};
#define IDS_ATTRS (ATTR_CMN_FSID | ATTR_CMN_OBJID | ATTR_CMN_CRTIME | ATTR_CMN_CHGTIME | ATTR_CMN_BKUPTIME | \
	ATTR_CMN_FILEID | ATTR_CMN_PARENTID | ATTR_CMN_ADDEDTIME | ATTR_CMN_DATA_PROTECT_FLAGS)

static void check_ids(const char* label, const struct ids_reply* reply, const struct stat* st, const struct stat* parent, int regular)
{
	printf("  ids %s\n", label);
	CHECK(reply->length == sizeof(*reply));
	const struct ids_body* body = &reply->body;

	CHECK(body->fileid == (uint64_t) st->st_ino);
	CHECK(body->parentid == (uint64_t) parent->st_ino);
	// the volume has 64-bit object IDs, so the 32-bit OBJID is undefined; ours is the low half of the file ID
	CHECK(body->objid.fid_objno == (uint32_t) st->st_ino && body->objid.fid_generation == 0);
	CHECK(body->chgtime.tv_sec == st->st_ctimespec.tv_sec && body->chgtime.tv_nsec == st->st_ctimespec.tv_nsec);
	// a value this emulation cannot know is zero
	CHECK(body->bkuptime.tv_sec == 0 && body->bkuptime.tv_nsec == 0);
	CHECK(body->addedtime.tv_sec == 0 && body->addedtime.tv_nsec == 0);
	// the class macOS reports for a file or directory whose class was never set (fcntl F_GETPROTECTIONCLASS)
	CHECK(body->protect == (regular ? 3u : 0u));
}

static void test_common(const char* dir, const char* file, const char* subdir)
{
	struct stat st, dst, sst;
	struct attrlist list = request(IDS_ATTRS, 0, 0, 0);
	struct ids_reply reply;
	int fd;

	CHECK(stat(file, &st) == 0 && stat(dir, &dst) == 0 && stat(subdir, &sst) == 0);

	// every attribute on its own, without ATTR_CMN_RETURNED_ATTRS: none is refused
	for (size_t i = 0; i < sizeof(ids_attrs) / sizeof(ids_attrs[0]); i++) {
		struct attrlist one = request(ids_attrs[i], 0, 0, 0);
		char buffer[128];

		errno = 0;
		if (getattrlist(file, &one, buffer, sizeof(buffer), 0) != 0) {
			printf("FAIL: common attribute 0x%x alone: errno %d\n", ids_attrs[i], errno);
			failures++;
		}
	}

	memset(&reply, 0, sizeof(reply));
	CHECK(getattrlist(file, &list, &reply, sizeof(reply), 0) == 0);
	check_ids("file", &reply, &st, &dst, 1);

	// a directory, whose parent is the directory above it
	memset(&reply, 0, sizeof(reply));
	CHECK(getattrlist(subdir, &list, &reply, sizeof(reply), 0) == 0);
	check_ids("directory", &reply, &sst, &dst, 0);

	// the descriptor form finds the same parent
	fd = open(file, O_RDONLY);
	CHECK(fd >= 0);
	memset(&reply, 0, sizeof(reply));
	CHECK(fgetattrlist(fd, &list, &reply, sizeof(reply), 0) == 0);
	check_ids("descriptor", &reply, &st, &dst, 1);
	close(fd);

	// the root of a volume has no parent directory and answers its own file ID (QUIRK: observed on macOS 26.7.3 and
	// 10.14.4 for "/" and other APFS volume roots)
	{
		struct attrlist parent_only = request(ATTR_CMN_PARENTID, 0, 0, 0);
		struct parent_reply root;
		struct stat root_st;

		memset(&root, 0, sizeof(root));
		CHECK(stat("/", &root_st) == 0);
		CHECK(getattrlist("/", &parent_only, &root, sizeof(root), 0) == 0);
		CHECK(root.parentid == (uint64_t) root_st.st_ino);
	}

	// a mount point other than "/" is the root of its own volume too (devfs and autofs refuse the attribute on macOS;
	// procfs, which only the guest lists, is no volume of files)
	{
		struct statfs* mounts;
		int count = getmntinfo(&mounts, MNT_NOWAIT), found = 0;

		for (int i = 0; i < count && !found; i++) {
			struct attrlist parent_only = request(ATTR_CMN_PARENTID, 0, 0, 0);
			struct parent_reply mount;
			struct stat mount_st;

			if (strcmp(mounts[i].f_mntonname, "/") == 0 || strcmp(mounts[i].f_fstypename, "devfs") == 0 ||
				strcmp(mounts[i].f_fstypename, "autofs") == 0 ||
				strcmp(mounts[i].f_fstypename, "proc") == 0 || stat(mounts[i].f_mntonname, &mount_st) != 0)
				continue;
			found = 1;
			memset(&mount, 0, sizeof(mount));
			CHECK(getattrlist(mounts[i].f_mntonname, &parent_only, &mount, sizeof(mount), 0) == 0);
			CHECK(mount.parentid == (uint64_t) mount_st.st_ino);
		}
		if (!found)
			printf("SKIP: no mount point other than / is listed\n");
	}

	// a symbolic link, not followed: its parent is the directory that holds the link, and it has no protection class
	{
		char link[700];
		struct attrlist link_list = request(ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_PARENTID | ATTR_CMN_DATA_PROTECT_FLAGS, 0, 0, 0);
		struct returned_reply link_reply;
		struct stat lst;

		snprintf(link, sizeof(link), "%s/link", dir);
		CHECK(symlink(file, link) == 0 && lstat(link, &lst) == 0);
		memset(&link_reply, 0, sizeof(link_reply));
		CHECK(getattrlist(link, &link_list, &link_reply, sizeof(link_reply), FSOPT_NOFOLLOW) == 0);
		CHECK((link_reply.returned.commonattr & ATTR_CMN_PARENTID) != 0);
		CHECK((link_reply.returned.commonattr & ATTR_CMN_DATA_PROTECT_FLAGS) == 0);
		CHECK(memcmp(link_reply.rest, &(uint64_t){ (uint64_t) dst.st_ino }, sizeof(uint64_t)) == 0);
		unlink(link);
	}
}

// ATTR_CMN_RETURNED_ATTRS says which of the attributes have a value: the ones this emulation cannot know are left out.
static void test_returned(const char* file)
{
	struct stat st;
	struct attrlist list = request(ATTR_CMN_RETURNED_ATTRS | IDS_ATTRS, 0, 0, 0);
	struct returned_reply reply;
	const attrgroup_t known = ATTR_CMN_FSID | ATTR_CMN_OBJID | ATTR_CMN_CHGTIME | ATTR_CMN_FILEID | ATTR_CMN_PARENTID |
		ATTR_CMN_DATA_PROTECT_FLAGS;

	CHECK(stat(file, &st) == 0);
	memset(&reply, 0, sizeof(reply));
	CHECK(getattrlist(file, &list, &reply, sizeof(reply), 0) == 0);
	CHECK((reply.returned.commonattr & known) == known);
	CHECK((reply.returned.commonattr & (ATTR_CMN_BKUPTIME | ATTR_CMN_ADDEDTIME)) == 0);

	// PACK_INVAL_ATTRS keeps a slot for each, zero filled
	{
		struct attrlist inval = request(ATTR_CMN_RETURNED_ATTRS | IDS_ATTRS, 0, 0, 0);
		struct ids_returned_reply wrapped;

		memset(&wrapped, 0xaa, sizeof(wrapped));
		CHECK(getattrlist(file, &inval, &wrapped, sizeof(wrapped), FSOPT_PACK_INVAL_ATTRS) == 0);
		CHECK(wrapped.body.bkuptime.tv_sec == 0 && wrapped.body.addedtime.tv_sec == 0);
		CHECK(wrapped.body.fileid == (uint64_t) st.st_ino);
	}
}

// What is still not answered stays ENOTSUP when ATTR_CMN_RETURNED_ATTRS is not asked for.
static void test_still_unsupported(const char* file)
{
	char buffer[256];
	struct attrlist document = request(ATTR_CMN_DOCUMENT_ID, 0, 0, 0);

	errno = 0;
	CHECK(getattrlist(file, &document, buffer, sizeof(buffer), FSOPT_ATTR_CMN_EXTENDED) == -1 && errno == ENOTSUP);
}

int main(int argc, char** argv)
{
	char base[512], file[700], subdir[700];
	char data[5000];
	int fd;

	snprintf(base, sizeof(base), "%s/getattrlist-ids-XXXXXX", argc > 1 ? argv[1] : "/tmp");
	if (mkdtemp(base) == NULL) {
		printf("FAIL: mkdtemp %s (errno %d)\n", base, errno);
		return 1;
	}
	snprintf(file, sizeof(file), "%s/file", base);
	snprintf(subdir, sizeof(subdir), "%s/sub", base);
	memset(data, 'x', sizeof(data));
	fd = open(file, O_CREAT | O_WRONLY | O_TRUNC, 0644);
	CHECK(fd >= 0 && write(fd, data, sizeof(data)) == (ssize_t) sizeof(data));
	close(fd);
	CHECK(mkdir(subdir, 0755) == 0);

	printf("test_common\n");
	test_common(base, file, subdir);
	printf("test_returned\n");
	test_returned(file);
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
	printf("PASS: getattrlist common identity attributes\n");
	return 0;
}
