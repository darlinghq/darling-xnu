/* Darwin guest regression. Compare the path and descriptor with getattrlist. */
#include <sys/attr.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <unistd.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// lstat of a symbolic link returns the birth time of the link, which is made later than its target.
static int link_birthtime(const char* target)
{
	char path[64];
	struct attrlist attrs = { .bitmapcount = ATTR_BIT_MAP_COUNT, .commonattr = ATTR_CMN_CRTIME | ATTR_CMN_RETURNED_ATTRS };
	struct __attribute__((packed)) {
		uint32_t length;
		attribute_set_t returned;
		struct timespec created;
	} result = {0};
	struct stat link;

	snprintf(path, sizeof(path), "%s.link", target);
	memset(&link, 0xa5, sizeof(link));
	usleep(50000);
	if (symlink(target, path))
		return 0;
	int ok = !getattrlist(path, &attrs, &result, sizeof(result), FSOPT_NOFOLLOW) && !lstat(path, &link);
	unlink(path);
	struct timespec expected = {0};
	if (result.returned.commonattr & ATTR_CMN_CRTIME)
		expected = result.created;
	return ok && link.st_birthtimespec.tv_sec == expected.tv_sec && link.st_birthtimespec.tv_nsec == expected.tv_nsec;
}

int main(void)
{
	char path[] = "/tmp/darling-birthtime.XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0)
		return 1;
	struct attrlist attrs = { .bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_CRTIME | ATTR_CMN_RETURNED_ATTRS };
	struct __attribute__((packed)) {
		uint32_t length;
		attribute_set_t returned;
		struct timespec created;
	} result = {0};
	struct stat a, b, c;
	memset(&a, 0xa5, sizeof(a));
	memset(&b, 0xa5, sizeof(b));
	memset(&c, 0xa5, sizeof(c));
	int ok = !getattrlist(path, &attrs, &result, sizeof(result), 0) &&
		!stat(path, &a) && !fstat(fd, &b) && !lstat(path, &c);
	struct timespec expected = {0};
	if (result.returned.commonattr & ATTR_CMN_CRTIME)
		expected = result.created;
	ok = ok && a.st_birthtimespec.tv_sec == expected.tv_sec &&
		a.st_birthtimespec.tv_nsec == expected.tv_nsec &&
		b.st_birthtimespec.tv_sec == expected.tv_sec &&
		b.st_birthtimespec.tv_nsec == expected.tv_nsec &&
		c.st_birthtimespec.tv_sec == expected.tv_sec &&
		c.st_birthtimespec.tv_nsec == expected.tv_nsec;
	ok = ok && link_birthtime(path);
	close(fd);
	unlink(path);
	puts(ok ? "PASS" : "FAIL");
	return !ok;
}
