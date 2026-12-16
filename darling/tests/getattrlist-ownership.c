// Compare the ownership of a directory created by this process through the
// three attribute entry points and stat(2).
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <unistd.h>

struct ownership {
	uint32_t length;
	attribute_set_t returned;
	uid_t uid;
	gid_t gid;
};

static int check_ownership(const char* label, int result, const struct ownership* attrs, const struct stat* st)
{
	if (result != 0) {
		perror(label);
		return 1;
	}

	const attrgroup_t expected = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_OWNERID | ATTR_CMN_GRPID;
	if (attrs->length == sizeof(*attrs) && attrs->returned.commonattr == expected &&
		attrs->uid == st->st_uid && attrs->gid == st->st_gid)
		return 0;

	fprintf(stderr, "%s: returned %#x, uid %u gid %u, expected uid %u gid %u\n",
		label, attrs->returned.commonattr, attrs->uid, attrs->gid, st->st_uid, st->st_gid);
	return 1;
}

int main(void)
{
	char path[] = "/tmp/darling-attr-ownership.XXXXXX";
	if (mkdtemp(path) == NULL) {
		perror("mkdtemp");
		return 1;
	}

	struct stat st;
	int fd = open(path, O_RDONLY | O_DIRECTORY);
	if (fd < 0 || fstat(fd, &st) != 0) {
		perror("open or fstat");
		if (fd >= 0)
			close(fd);
		rmdir(path);
		return 1;
	}

	struct attrlist request = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_OWNERID | ATTR_CMN_GRPID,
	};
	struct ownership named = {0}, relative = {0}, descriptor = {0};
	int failed = check_ownership("getattrlist",
		getattrlist(path, &request, &named, sizeof(named), 0), &named, &st);
	failed |= check_ownership("getattrlistat",
		getattrlistat(fd, ".", &request, &relative, sizeof(relative), 0), &relative, &st);
	failed |= check_ownership("fgetattrlist",
		fgetattrlist(fd, &request, &descriptor, sizeof(descriptor), 0), &descriptor, &st);

	close(fd);
	rmdir(path);
	return failed;
}
