// Copyright (C) 2026 Lubos Dolezel
//
// chmodx_np() and fchmodx_np() change only what the filesec holds.
//   clang chmodx-partial.c -o chmodx-partial && ./chmodx-partial
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/acl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

static int failures;
static char path[] = "/tmp/chmodx-partial.XXXXXX";

static void check(const char* what, int ret, mode_t want)
{
	struct stat st;
	int err = errno;
	if (stat(path, &st) != 0 || ret != 0 || (st.st_mode & 07777) != want || st.st_uid != geteuid()) {
		printf("FAIL %s: ret=%d errno=%d mode=%o want=%o\n", what, ret, err, st.st_mode & 07777, want);
		failures++;
	}
}

static int set_mode(int fd, mode_t mode)
{
	filesec_t fsec = filesec_init();
	filesec_set_property(fsec, FILESEC_MODE, &mode);
	int ret = fd < 0 ? chmodx_np(path, fsec) : fchmodx_np(fd, fsec);
	filesec_free(fsec);
	return ret;
}

int main(void)
{
	int fd = mkstemp(path);
	if (fd < 0) {
		perror("mkstemp");
		return 2;
	}
	gid_t gid = getegid();
	fchown(fd, -1, gid);
	fchmod(fd, 0640);

	acl_t acl = acl_init(1);
	check("acl_set_file", acl_set_file(path, ACL_TYPE_EXTENDED, acl), 0640);
	check("acl_set_fd", acl_set_fd(fd, acl), 0640);

	check("chmodx_np mode", set_mode(-1, 0604), 0604);
	check("fchmodx_np mode", set_mode(fd, 0600), 0600);

	// a set-ID bit survives an owner given in the same call
	filesec_t fsec = filesec_init();
	uid_t uid = geteuid();
	mode_t mode = 04755;
	filesec_set_property(fsec, FILESEC_OWNER, &uid);
	filesec_set_property(fsec, FILESEC_MODE, &mode);
	check("chmodx_np owner+setuid", chmodx_np(path, fsec), 04755);
	fchmod(fd, 0600);
	check("fchmodx_np owner+setuid", fchmodx_np(fd, fsec), 04755);
	filesec_free(fsec);

	errno = 0;
	if (acl_set_file("/tmp/chmodx-partial.missing", ACL_TYPE_EXTENDED, acl) != -1 || errno != ENOENT) {
		printf("FAIL missing file: errno=%d\n", errno);
		failures++;
	}

	acl_free(acl);
	close(fd);
	unlink(path);
	printf("%s (failures=%d)\n", failures ? "FAIL" : "PASS", failures);
	return failures != 0;
}
