// rmdir(), unlinkat(AT_REMOVEDIR) and rename() of a name ending in "." (rename also "..") fail with EINVAL and
// leave the directory alone (rmdir(2), rename(2)). Extracting an installer package with pax lost its working
// directory when "rmdir ." removed it. The expected errors are those macOS 26.7.3 gives for the same calls.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/stdio.h>
#include <unistd.h>

static int failures;

static void expect(const char* what, int result, int error)
{
	if (error ? (result != -1 || errno != error) : result != 0) {
		printf("FAIL: %s: result %d errno %d, expected errno %d\n", what, result, errno, error);
		failures++;
	}
}

int main(void)
{
	char dir[] = "/tmp/dot-names-XXXXXX";
	struct stat st;

	if (!mkdtemp(dir) || chdir(dir) || mkdir("a", 0755) || chdir("a")) {
		printf("FAIL: scratch directory\n");
		return 1;
	}
	expect("rmdir .", rmdir("."), EINVAL);
	expect("rmdir ./", rmdir("./"), EINVAL);
	expect("unlinkat . AT_REMOVEDIR", unlinkat(AT_FDCWD, ".", AT_REMOVEDIR), EINVAL);
	expect("unlink .", unlink("."), EPERM);
	expect("rename . ../x", rename(".", "../x"), EINVAL);
	expect("renamex_np . ../x", renamex_np(".", "../x", RENAME_EXCL), EINVAL);
	if (chdir(dir))
		return 1;
	expect("rmdir a/.", rmdir("a/."), EINVAL);
	expect("rmdir a/./", rmdir("a/./"), EINVAL);
	expect("rmdir a/..", rmdir("a/.."), ENOTEMPTY);
	expect("rmdir nx/.", rmdir("nx/."), ENOENT);
	expect("rename a/. y", rename("a/.", "y"), EINVAL);
	expect("rename a/.. y", rename("a/..", "y"), EINVAL);
	if (mkdir("b", 0755))
		return 1;
	expect("rename b a/.", rename("b", "a/."), EINVAL);
	expect("rename b a/..", rename("b", "a/.."), EINVAL);
	expect("rename nx/. y", rename("nx/.", "y"), ENOENT);
	expect("a is still there", stat("a", &st), 0);
	expect("b is still there", stat("b", &st), 0);
	rmdir("a");
	rmdir("b");
	chdir("/");
	rmdir(dir);
	if (!failures)
		printf("PASS\n");
	return failures != 0;
}
