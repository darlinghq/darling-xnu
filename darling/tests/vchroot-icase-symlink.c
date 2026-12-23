// Host test of vchroot_expand(): a symbolic link found under another spelling (case-insensitive lookup) is followed
// by the walk, inside the guest's root, as one spelled exactly. Build and run:
//   T=$(mktemp -d) && mkdir -p $T/inc/darling && ln -s $PWD/darling/src/libsystem_kernel/emulation/include $T/inc/darling/emulation
//   cc -g -O1 -Wall -I$T/inc -o $T/test darling/tests/vchroot-icase-symlink.c && $T/test
// Expected output: PASS vchroot icase symlink

#define TEST 1
#define LINUX_AT_SYMLINK_NOFOLLOW AT_SYMLINK_NOFOLLOW
#include "../src/libsystem_kernel/emulation/src/linux_premigration/name_equivalence.c"
#define main vchroot_cli_main
#include "../src/libsystem_kernel/emulation/src/linux_premigration/vchroot_userspace.c"
#undef main

static int failures;
static char P[600];

static void die(const char* what)
{
	printf("FAIL setup: %s: %s\n", what, strerror(errno));
	exit(2);
}

static const char* host(const char* rel)
{
	static char p[1400];
	snprintf(p, sizeof(p), "%s%s", P, rel);
	return p;
}

static void expect(const char* path, bool follow, const char* want_rel)
{
	struct vchroot_expand_args a;
	memset(&a, 0, sizeof(a));
	strncpy(a.path, path, sizeof(a.path) - 1);
	a.flags = follow ? VCHROOT_FOLLOW : 0;
	a.dfd = -100;
	int rv = vchroot_expand(&a);
	const char* want = host(want_rel);
	if (rv != 0 || strcmp(a.path, want) != 0)
	{
		failures++;
		printf("FAIL %s: rv=%d, got \"%s\", wanted \"%s\"\n", path, rv, a.path, want);
	}
}

int main(void)
{
	const char* tmp = getenv("TMPDIR");
	char tmpl[500];
	snprintf(tmpl, sizeof(tmpl), "%s/vchroot-icase-symlink-XXXXXX", tmp ? tmp : "/tmp");
	if (!mkdtemp(tmpl) || !realpath(tmpl, P))
		die("mkdtemp");
	if (mkdir(host("/dir"), 0755) || close(open(host("/dir/file"), O_CREAT | O_WRONLY, 0644)) ||
		symlink("/dir", host("/abs")) || symlink("dir/file", host("/last")))
		die("populate");
	int pfd = open(P, O_RDONLY | O_DIRECTORY);
	if (pfd < 0)
		die("open prefix");
	__darling_vchroot(pfd);
	close(pfd);

	expect("/ABS/file", true, "/dir/file"); // an absolute link stays inside the guest's root
	expect("/LAST", true, "/dir/file");
	expect("/LAST", false, "/last");

	if (unlink(host("/last")) || unlink(host("/abs")) || unlink(host("/dir/file")) || rmdir(host("/dir")) || rmdir(P))
		die("remove");
	if (failures)
		return 1;
	printf("PASS vchroot icase symlink\n");
	return 0;
}
