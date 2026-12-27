// Copyright (C) 2026 Lubos Dolezel
//
// getattrlist(2): attributes that identify and place an object (OBJPERMANENTID, PAROBJID, ATTR_CMNEXT_RELPATH, LINKID,
// NOFIRMLINKPATH, REALDEVID, REALFSID), its text encoding, access control list and owner UUIDs, the sizes of a directory,
// the device type of a special file, and ATTR_CMNEXT_RECURSIVE_GENCOUNT. The expected values follow getattrlist(2) and
// are compared with stat(2), statfs(2) and realpath(3) of the same object, so the test passes on macOS too (26.7.3 and
// 27.3). An optional first argument is the directory to test in.
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/fsgetpath.h>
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

enum group { COMMON, DIRECTORY, REGULAR, EXTENDED };

struct answer {
	uint32_t length;         // of the whole result
	int returned;            // the attribute is in ATTR_CMN_RETURNED_ATTRS (only if that was asked for)
	unsigned char data[1200]; // from the attribute's place on
};

// Asks for one attribute, with or without ATTR_CMN_RETURNED_ATTRS. Returns 0 or the error.
static int ask(const char* path, enum group group, attrgroup_t bit, int withReturned, struct answer* answer)
{
	struct attrlist list = { .bitmapcount = ATTR_BIT_MAP_COUNT };
	unsigned char buffer[1200];
	attribute_set_t returned = { 0 };
	size_t start = sizeof(uint32_t) + (withReturned ? sizeof(returned) : 0);

	if (group == COMMON) list.commonattr = bit;
	if (group == DIRECTORY) list.dirattr = bit;
	if (group == REGULAR) list.fileattr = bit;
	if (group == EXTENDED) list.forkattr = bit;
	if (withReturned) list.commonattr |= ATTR_CMN_RETURNED_ATTRS;
	memset(buffer, 0xee, sizeof(buffer));
	memset(answer, 0, sizeof(*answer));
	if (getattrlist(path, &list, buffer, sizeof(buffer), FSOPT_NOFOLLOW | (group == EXTENDED ? FSOPT_ATTR_CMN_EXTENDED : 0)) != 0)
		return errno;
	memcpy(&answer->length, buffer, sizeof(answer->length));
	if (withReturned) {
		memcpy(&returned, buffer + sizeof(uint32_t), sizeof(returned));
		attrgroup_t got = group == COMMON ? returned.commonattr : group == DIRECTORY ? returned.dirattr :
			group == REGULAR ? returned.fileattr : returned.forkattr;
		answer->returned = (got & bit) != 0;
	}
	memcpy(answer->data, buffer + start, sizeof(buffer) - start);
	return 0;
}

// The attribute has the given bytes, in both forms of the call.
static void expect(int line, const char* path, enum group group, attrgroup_t bit, const void* value, size_t size)
{
	for (int with = 0; with < 2; with++) {
		struct answer answer;
		int error = ask(path, group, bit, with, &answer);
		uint32_t length = (uint32_t)(sizeof(uint32_t) + (with ? sizeof(attribute_set_t) : 0) + size);

		if (error || answer.length != length || (with && !answer.returned) || memcmp(answer.data, value, size) != 0) {
			printf("FAIL %d: %s group %d attribute 0x%x (%s): error %d, length %u, expected %u, returned %d, data",
				line, path, group, bit, with ? "with returned attributes" : "alone", error, answer.length, length, answer.returned);
			for (size_t i = 0; i < size; i++) printf(" %02x", answer.data[i]);
			printf("\n");
			failures++;
		}
	}
}
#define EXPECT(path, group, bit, value) expect(__LINE__, path, group, bit, &(value), sizeof(value))

static void expect_string(int line, const char* path, attrgroup_t bit, const char* text)
{
	for (int with = 0; with < 2; with++) {
		struct answer answer;
		int error = ask(path, EXTENDED, bit, with, &answer);
		attrreference_t reference;

		memcpy(&reference, answer.data, sizeof(reference));
		if (error || (with && !answer.returned) || reference.attr_length != strlen(text) + 1 ||
			reference.attr_dataoffset != (int32_t)sizeof(reference) ||
			memcmp(answer.data + reference.attr_dataoffset, text, strlen(text) + 1) != 0) {
			printf("FAIL %d: %s attribute 0x%x: error %d, offset %d, length %u, expected \"%s\"\n", line, path, bit, error,
				reference.attr_dataoffset, reference.attr_length, text);
			failures++;
		}
	}
}
#define EXPECT_STRING(path, bit, text) expect_string(__LINE__, path, bit, text)

// The attribute does not apply to this kind of object: no room and not returned.
static void expect_nothing(int line, const char* path, enum group group, attrgroup_t bit)
{
	struct answer answer;
	int error = ask(path, group, bit, 0, &answer);

	if (error || answer.length != sizeof(uint32_t) || (error = ask(path, group, bit, 1, &answer)) != 0 || answer.returned) {
		printf("FAIL %d: %s group %d attribute 0x%x: error %d, length %u, returned %d\n", line, path, group, bit, error,
			answer.length, answer.returned);
		failures++;
	}
}
#define EXPECT_NOTHING(path, group, bit) expect_nothing(__LINE__, path, group, bit)

static fsobj_id_t object_id(ino_t inode)
{
	fsobj_id_t id = { (uint32_t)inode, 0 };
	return id;
}

static void test_object(const char* path, const char* parent)
{
	struct stat st, pst;
	struct statfs fs;
	const uint32_t unicode = 0x7e; // kTextEncodingMacUnicode
	const unsigned char zero[16] = { 0 };

	CHECK(lstat(path, &st) == 0 && stat(parent, &pst) == 0 && statfs(parent, &fs) == 0);
	// (a hard link has an ID of its own on APFS: compared for objects with one name only)
	EXPECT(path, COMMON, ATTR_CMN_OBJPERMANENTID, ((fsobj_id_t[]){ object_id(st.st_ino) }));
	EXPECT(path, COMMON, ATTR_CMN_PAROBJID, ((fsobj_id_t[]){ object_id(pst.st_ino) }));
	EXPECT(path, COMMON, ATTR_CMN_SCRIPT, unicode);
	// QUIRK: zero for an owner and a group that were never set as a UUID
	EXPECT(path, COMMON, ATTR_CMN_UUID, zero);
	EXPECT(path, COMMON, ATTR_CMN_GRPUUID, zero);
	EXPECT(path, EXTENDED, ATTR_CMNEXT_LINKID, ((uint64_t[]){ st.st_ino }));
	EXPECT(path, EXTENDED, ATTR_CMNEXT_REALDEVID, st.st_dev);
	EXPECT(path, EXTENDED, ATTR_CMNEXT_REALFSID, fs.f_fsid);
	EXPECT(path, EXTENDED, ATTR_CMNEXT_RECURSIVE_GENCOUNT, ((uint64_t[]){ 0 }));

	// QUIRK: an object without an access control list has an empty value, and is not in ATTR_CMN_RETURNED_ATTRS
	struct answer answer;
	attrreference_t reference;
	CHECK(ask(path, COMMON, ATTR_CMN_EXTENDED_SECURITY, 0, &answer) == 0);
	memcpy(&reference, answer.data, sizeof(reference));
	CHECK(answer.length == sizeof(uint32_t) + sizeof(reference));
	CHECK(reference.attr_dataoffset == (int32_t)sizeof(reference) && reference.attr_length == 0);
	CHECK(ask(path, COMMON, ATTR_CMN_EXTENDED_SECURITY, 1, &answer) == 0);
	CHECK(answer.length == sizeof(uint32_t) + sizeof(attribute_set_t) + sizeof(reference) && !answer.returned);
}

static void test_paths(const char* path, const char* parent, const char* name)
{
	char real[PATH_MAX], full[PATH_MAX + 64];
	struct answer answer;
	attrreference_t reference;

	CHECK(realpath(parent, real) != NULL);
	snprintf(full, sizeof(full), "%s/%s", real, name);

	// The path without firmlinks is the path, unless a firmlink leads there: then it is below the data volume.
	CHECK(ask(path, EXTENDED, ATTR_CMNEXT_NOFIRMLINKPATH, 0, &answer) == 0);
	memcpy(&reference, answer.data, sizeof(reference));
	const char* text = (const char*)answer.data + reference.attr_dataoffset;
	if (strncmp(text, "/System/Volumes/Data/", 21) == 0)
		text += 20;
	CHECK(reference.attr_length > 0 && strcmp(text, full) == 0);

	// The path below the mount point, with a slash in front. (f_mntonname cannot tell it on macOS, where "/" and the data volume share a tree:
	// the path below "/" is taken for both.)
	struct statfs fs;
	CHECK(statfs(parent, &fs) == 0);
	size_t mount = strlen(fs.f_mntonname);
	if (mount == 1 || strcmp(fs.f_mntonname, "/System/Volumes/Data") == 0)
		EXPECT_STRING(path, ATTR_CMNEXT_RELPATH, full);
	else if (strncmp(full, fs.f_mntonname, mount) == 0 && full[mount] == '/')
		EXPECT_STRING(path, ATTR_CMNEXT_RELPATH, full + mount);
	else
		printf("SKIP: %s is not below its mount point %s\n", full, fs.f_mntonname);
}

static void test_all_in_one(const char* path)
{
	struct attrlist list = { .bitmapcount = ATTR_BIT_MAP_COUNT, .commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_NAME,
		.forkattr = ATTR_CMNEXT_RELPATH | ATTR_CMNEXT_LINKID | ATTR_CMNEXT_NOFIRMLINKPATH | ATTR_CMNEXT_REALDEVID };
#pragma pack(push, 4)
	struct {
		uint32_t length;
		attribute_set_t returned;
		attrreference_t name;
		attrreference_t relative;
		uint64_t link;
		attrreference_t canonical;
		dev_t device;
		char text[3 * PATH_MAX];
	} reply;
#pragma pack(pop)
	struct stat st;

	// several strings at once: each reference leads to its own text, and the attributes keep their order
	memset(&reply, 0, sizeof(reply));
	CHECK(lstat(path, &st) == 0);
	CHECK(getattrlist(path, &list, &reply, sizeof(reply), FSOPT_NOFOLLOW | FSOPT_ATTR_CMN_EXTENDED) == 0);
	CHECK(reply.returned.forkattr == list.forkattr);
	CHECK(reply.link == st.st_ino && reply.device == st.st_dev);
	const char* name = (const char*)&reply.name + reply.name.attr_dataoffset;
	const char* relative = (const char*)&reply.relative + reply.relative.attr_dataoffset;
	const char* canonical = (const char*)&reply.canonical + reply.canonical.attr_dataoffset;
	CHECK(strcmp(name, strrchr(path, '/') + 1) == 0);
	CHECK(strlen(relative) + 1 == reply.relative.attr_length && strlen(canonical) + 1 == reply.canonical.attr_length);
	CHECK(strlen(canonical) >= strlen(relative) && strcmp(canonical + strlen(canonical) - strlen(relative), relative) == 0);
	CHECK(canonical + reply.canonical.attr_length <= (const char*)&reply + reply.length);

	// too small a buffer still gets the full length
	uint32_t small = 0;
	CHECK(getattrlist(path, &list, &small, sizeof(small), FSOPT_NOFOLLOW | FSOPT_ATTR_CMN_EXTENDED) == 0);
	CHECK(small == reply.length);

	// the extended attributes need their option
	errno = 0;
	CHECK(getattrlist(path, &list, &reply, sizeof(reply), FSOPT_NOFOLLOW) == -1 && errno == EINVAL);
}

// The ID of the link leads fsgetpath() to the object.
static void test_link_id(const char* path)
{
	struct answer answer;
	struct statfs fs;
	uint64_t link;
	char found[PATH_MAX], real[PATH_MAX];

	CHECK(ask(path, EXTENDED, ATTR_CMNEXT_LINKID, 0, &answer) == 0);
	memcpy(&link, answer.data, sizeof(link));
	CHECK(statfs(path, &fs) == 0 && realpath(path, real) != NULL);
	CHECK(fsgetpath(found, sizeof(found), &fs.f_fsid, link) > 0 && strcmp(found, real) == 0);
}

static void test_descriptor(const char* path)
{
	struct attrlist list = { .bitmapcount = ATTR_BIT_MAP_COUNT, .forkattr = ATTR_CMNEXT_RELPATH };
	char byPath[2048], byDescriptor[2048];
	int fd = open(path, O_RDONLY);

	memset(byPath, 0, sizeof(byPath));
	memset(byDescriptor, 0, sizeof(byDescriptor));
	CHECK(fd >= 0 && getattrlist(path, &list, byPath, sizeof(byPath), FSOPT_ATTR_CMN_EXTENDED) == 0);
	CHECK(fgetattrlist(fd, &list, byDescriptor, sizeof(byDescriptor), FSOPT_ATTR_CMN_EXTENDED) == 0);
	CHECK(memcmp(byPath, byDescriptor, sizeof(byPath)) == 0);
	close(fd);
}

static void test_bulk(const char* directory, const char* name)
{
	struct attrlist list = { .bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_NAME | ATTR_CMN_PAROBJID | ATTR_CMN_FILEID,
		.dirattr = ATTR_DIR_DATALENGTH, .forkattr = ATTR_CMNEXT_LINKID };
	struct stat st;
	char buffer[4096];
	int fd = open(directory, O_RDONLY), count, found = 0;

	CHECK(fd >= 0 && fstat(fd, &st) == 0);
	while ((count = getattrlistbulk(fd, &list, buffer, sizeof(buffer), 0)) > 0) {
		char* entry = buffer;
		for (int i = 0; i < count; i++) {
#pragma pack(push, 4)
			struct { uint32_t length; attribute_set_t returned; attrreference_t name; fsobj_id_t parent; uint64_t file; } head;
#pragma pack(pop)
			memcpy(&head, entry, sizeof(head));
			if (strcmp(entry + offsetof(__typeof__(head), name) + head.name.attr_dataoffset, name) == 0) {
				uint64_t link;
				found = 1;
				CHECK(head.returned.commonattr == list.commonattr && head.returned.forkattr == ATTR_CMNEXT_LINKID);
				CHECK(head.returned.dirattr == 0 && head.parent.fid_objno == (uint32_t)st.st_ino);
				memcpy(&link, entry + sizeof(head), sizeof(link));
				CHECK(link == head.file);
			}
			entry += head.length;
		}
	}
	CHECK(count == 0 && found);
	close(fd);
}

int main(int argc, char** argv)
{
	char directory[PATH_MAX], file[PATH_MAX], link[PATH_MAX], sub[PATH_MAX];
	struct stat st;

	snprintf(directory, sizeof(directory), "%s/getattrlist-extended.XXXXXX", argc > 1 ? argv[1] : "/tmp");
	if (!mkdtemp(directory)) {
		perror("mkdtemp");
		return 1;
	}
	snprintf(file, sizeof(file), "%s/file", directory);
	snprintf(link, sizeof(link), "%s/link", directory);
	snprintf(sub, sizeof(sub), "%s/sub", directory);
	int fd = open(file, O_CREAT | O_WRONLY, 0644);
	CHECK(fd >= 0 && write(fd, "text", 4) == 4 && close(fd) == 0);
	CHECK(symlink("file", link) == 0 && mkdir(sub, 0755) == 0);

	const char* const names[] = { "file", "link", "sub" };
	const char* const paths[] = { file, link, sub };
	for (int i = 0; i < 3; i++) {
		test_object(paths[i], directory);
		test_paths(paths[i], directory, names[i]);
		test_all_in_one(paths[i]);
	}
	test_descriptor(file);
	test_link_id(file);
	test_bulk(directory, "file");

	// the sizes of a directory; a file has none
	CHECK(stat(sub, &st) == 0);
	EXPECT(sub, DIRECTORY, ATTR_DIR_ALLOCSIZE, ((off_t[]){ st.st_blocks * 512 }));
	EXPECT(sub, DIRECTORY, ATTR_DIR_IOBLOCKSIZE, ((uint32_t[]){ (uint32_t)st.st_blksize }));
	EXPECT(sub, DIRECTORY, ATTR_DIR_DATALENGTH, st.st_size);
	EXPECT_NOTHING(file, DIRECTORY, ATTR_DIR_ALLOCSIZE);
	EXPECT_NOTHING(file, DIRECTORY, ATTR_DIR_IOBLOCKSIZE);
	EXPECT_NOTHING(file, DIRECTORY, ATTR_DIR_DATALENGTH);

	// the device type of a special file; zero for a regular one, and a directory has none
	CHECK(stat("/dev/null", &st) == 0 && S_ISCHR(st.st_mode));
	EXPECT("/dev/null", REGULAR, ATTR_FILE_DEVTYPE, st.st_rdev);
	EXPECT(file, REGULAR, ATTR_FILE_DEVTYPE, ((uint32_t[]){ 0 }));
	EXPECT_NOTHING(sub, REGULAR, ATTR_FILE_DEVTYPE);

	// "/" is its own parent and is called "/" on its volume
	CHECK(stat("/", &st) == 0);
	EXPECT("/", COMMON, ATTR_CMN_PAROBJID, ((fsobj_id_t[]){ object_id(st.st_ino) }));
	EXPECT_STRING("/", ATTR_CMNEXT_RELPATH, "/");
	EXPECT_STRING("/", ATTR_CMNEXT_NOFIRMLINKPATH, "/");

	unlink(file);
	unlink(link);
	rmdir(sub);
	rmdir(directory);
	printf(failures ? "FAILED: %d\n" : "PASSED\n", failures);
	return failures != 0;
}
