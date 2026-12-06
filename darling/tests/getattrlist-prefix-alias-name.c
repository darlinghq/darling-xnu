// getattrlist(2) ATTR_CMN_NAME for the prefix directory spelled through the host: /Volumes/SystemRoot/<prefix> is the same
// directory as the guest's "/". "/" itself is named "/", but the alias has its own entry name (its last path component), and
// Libc's realpath() copies that name back into the path it is resolving. With "/" as the name, the walk moved to the parent
// of the prefix and failed with ENOENT on the next component, which made every program that asks for the real path of its own
// executable (clang: getMainExecutable) end up with an empty path.
// Argument: the host spelling of the guest's root, as seen from the guest (/Volumes/SystemRoot/<path of the prefix>), with no
// symbolic link in it.
#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;

#define CHECK(cond) do { \
	if (!(cond)) { \
		printf("FAIL %d: %s (errno %d)\n", __LINE__, #cond, errno); \
		failures++; \
	} \
} while (0)

#pragma pack(push, 4)
struct name_reply {
	uint32_t length;
	attrreference_t name;
	char data[PATH_MAX];
};
#pragma pack(pop)

// Returns 0 and the name through out, or the errno of a failed call.
static int name_of(const char* path, unsigned long options, char* out, size_t outsize)
{
	struct attrlist list;
	struct name_reply reply;

	memset(&list, 0, sizeof(list));
	list.bitmapcount = ATTR_BIT_MAP_COUNT;
	list.commonattr = ATTR_CMN_NAME;
	memset(&reply, 0, sizeof(reply));
	if (getattrlist(path, &list, &reply, sizeof(reply), options) != 0)
		return errno ? errno : -1;
	const char* name = (const char*)&reply.name + reply.name.attr_dataoffset;
	if (reply.name.attr_length == 0 || strlen(name) + 1 > outsize)
		return -1;
	strcpy(out, name);
	return 0;
}

static int same_object(const char* a, const char* b)
{
	struct stat sa, sb;

	return stat(a, &sa) == 0 && stat(b, &sb) == 0 && sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

static void expect_name(const char* path, unsigned long options, const char* expected)
{
	char name[PATH_MAX];
	int rv = name_of(path, options, name, sizeof(name));

	if (rv != 0 || strcmp(name, expected) != 0) {
		printf("FAIL: ATTR_CMN_NAME of %s (options %lu) is [%s] (rv %d), expected [%s]\n",
			path, options, rv == 0 ? name : "", rv, expected);
		failures++;
	}
}

int main(int argc, char** argv)
{
	char path[PATH_MAX];
	char resolved[PATH_MAX];
	char tmpdir[] = "/tmp/getattrlist-alias-XXXXXX";
	char link[PATH_MAX];

	if (argc != 2 || argv[1][0] != '/' || strlen(argv[1]) < 2 || strlen(argv[1]) > PATH_MAX - 64) {
		printf("usage: %s /Volumes/SystemRoot/<prefix>\n", argv[0]);
		return 2;
	}
	char* alias = argv[1];
	size_t alias_len = strlen(alias);
	while (alias_len > 1 && alias[alias_len - 1] == '/')
		alias[--alias_len] = '\0';
	const char* last = strrchr(alias, '/') + 1;

	struct stat root_st, alias_st;
	CHECK(stat("/", &root_st) == 0);
	CHECK(stat(alias, &alias_st) == 0);
	CHECK(root_st.st_dev == alias_st.st_dev && root_st.st_ino == alias_st.st_ino);

	// "/" keeps the name of a volume root
	expect_name("/", FSOPT_NOFOLLOW, "/");
	expect_name("/", 0, "/");

	// the alias is named by its last path component, with or without a trailing slash
	expect_name(alias, FSOPT_NOFOLLOW, last);
	expect_name(alias, 0, last);
	snprintf(path, sizeof(path), "%s/", alias);
	expect_name(path, FSOPT_NOFOLLOW, last);

	// the object below it keeps the name it always had
	snprintf(path, sizeof(path), "%s/usr", alias);
	expect_name(path, FSOPT_NOFOLLOW, "usr");

	// a path that ends in "." or ".." names the directory it reaches, not the component before it
	snprintf(path, sizeof(path), "%s/.", alias);
	expect_name(path, FSOPT_NOFOLLOW, "/");
	snprintf(path, sizeof(path), "%s/usr/..", alias);
	expect_name(path, FSOPT_NOFOLLOW, "/");

	// the consequence: realpath() walks through the alias. Where the prefix is a mount of its own (an overlay), Libc's
	// realpath() sees the device change at the alias and continues from the volume's mount point instead, so the result
	// is the guest spelling ("/usr"); otherwise it keeps the host spelling. Either names the same object.
	snprintf(path, sizeof(path), "%s/usr", alias);
	CHECK(realpath(path, resolved) != NULL);
	CHECK(strcmp(resolved, path) == 0 || strcmp(resolved, "/usr") == 0);
	CHECK(same_object(resolved, path));
	CHECK(realpath(alias, resolved) != NULL);
	CHECK(strcmp(resolved, alias) == 0 || strcmp(resolved, "/") == 0);
	CHECK(same_object(resolved, alias));

	// a symbolic link to "/" keeps its own name when it is not followed, and is named "/" when it is
	CHECK(mkdtemp(tmpdir) != NULL);
	snprintf(link, sizeof(link), "%s/rootlink", tmpdir);
	CHECK(symlink("/", link) == 0);
	expect_name(link, FSOPT_NOFOLLOW, "rootlink");
	expect_name(link, 0, "/");
	unlink(link);
	rmdir(tmpdir);

	if (failures) {
		printf("FAIL: %d failure(s)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
