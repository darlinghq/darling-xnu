// renamex_np(2) and renameatx_np(2): RENAME_SWAP exchanges two existing names atomically, RENAME_EXCL refuses to
// replace an existing destination, flags 0 behave like rename(2). Black-box checks of the documented contract
// (renamex_np(2) on macOS); a missing syscall (ENOSYS) fails the rename checks.
// Optional argument: a directory on a file system without RENAME_NOREPLACE / RENAME_EXCHANGE (on Linux a FUSE mount
// such as libfuse's passthrough_ll, or NFS), where the same checks run again: Darling emulates both there (x86sim#630).
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_failures;
static char g_dir[1024] = "/tmp/renamex-np-XXXXXX";

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %d: %s (errno %d)\n", __LINE__, #cond, errno); g_failures++; } } while (0)

static const char* path(const char* name)
{
	static char buffers[8][256];
	static int next;
	char* buffer = buffers[next++ % 8];

	snprintf(buffer, 256, "%s/%s", g_dir, name);
	return buffer;
}

static void write_file(const char* name, const char* contents)
{
	int fd = open(path(name), O_CREAT | O_WRONLY | O_TRUNC, 0600);

	CHECK(fd >= 0);
	if (fd >= 0)
	{
		CHECK(write(fd, contents, strlen(contents)) == (ssize_t) strlen(contents));
		close(fd);
	}
}

static int has_contents(const char* name, const char* expected)
{
	char buffer[64] = {0};
	int fd = open(path(name), O_RDONLY);
	ssize_t length;

	if (fd < 0)
		return 0;
	length = read(fd, buffer, sizeof(buffer) - 1);
	close(fd);
	return length >= 0 && strcmp(buffer, expected) == 0;
}

static int exists(const char* name)
{
	struct stat st;

	return lstat(path(name), &st) == 0;
}

static int remove_entry(const char* entry, const struct stat* st, int type, struct FTW* position)
{
	(void) st;
	(void) type;
	(void) position;
	return remove(entry);
}

static int run(void)
{
	int dirfd, subfd;

	if (mkdtemp(g_dir) == NULL)
	{
		printf("FAIL: mkdtemp %s (errno %d)\n", g_dir, errno);
		g_failures++;
		return 1;
	}

	// flags 0 is rename(2): the destination is replaced
	write_file("a", "A");
	write_file("b", "B");
	CHECK(renamex_np(path("a"), path("b"), 0) == 0);
	CHECK(!exists("a") && has_contents("b", "A"));

	// RENAME_EXCL: an existing destination is EEXIST and nothing changes; a free name works
	write_file("c", "C");
	errno = 0;
	CHECK(renamex_np(path("c"), path("b"), RENAME_EXCL) == -1 && errno == EEXIST);
	CHECK(has_contents("c", "C") && has_contents("b", "A"));
	CHECK(renamex_np(path("c"), path("d"), RENAME_EXCL) == 0);
	CHECK(!exists("c") && has_contents("d", "C"));

	// RENAME_SWAP: both names stay and exchange their files
	CHECK(renamex_np(path("b"), path("d"), RENAME_SWAP) == 0);
	CHECK(has_contents("b", "C") && has_contents("d", "A"));

	// RENAME_SWAP needs both names to exist
	errno = 0;
	CHECK(renamex_np(path("b"), path("missing"), RENAME_SWAP) == -1 && errno == ENOENT);
	errno = 0;
	CHECK(renamex_np(path("missing"), path("b"), RENAME_SWAP) == -1 && errno == ENOENT);
	CHECK(has_contents("b", "C"));
	CHECK(!exists("missing"));

	// a file and a directory can be swapped
	CHECK(mkdir(path("dir"), 0700) == 0);
	write_file("dir/inner", "I");
	CHECK(renamex_np(path("b"), path("dir"), RENAME_SWAP) == 0);
	CHECK(has_contents("b/inner", "I") && has_contents("dir", "C"));

	// RENAME_SWAP and RENAME_EXCL together are invalid, and so is a bit that is not a flag
	errno = 0;
	CHECK(renamex_np(path("b"), path("d"), RENAME_SWAP | RENAME_EXCL) == -1 && errno == EINVAL);
	errno = 0;
	CHECK(renamex_np(path("b"), path("d"), 0x8) == -1 && errno == EINVAL);

	// an empty or missing source is ENOENT
	errno = 0;
	CHECK(renamex_np("", path("e"), 0) == -1 && errno == ENOENT);
	errno = 0;
	CHECK(renamex_np(path("missing"), path("e"), 0) == -1 && errno == ENOENT);

	// renameatx_np takes a directory descriptor for each name: the source is in g_dir, the destination in "sub"
	CHECK(mkdir(path("sub"), 0700) == 0);
	dirfd = open(g_dir, O_RDONLY | O_DIRECTORY);
	subfd = open(path("sub"), O_RDONLY | O_DIRECTORY);
	CHECK(dirfd >= 0 && subfd >= 0);
	write_file("f", "F");
	CHECK(renameatx_np(dirfd, "f", subfd, "g", RENAME_EXCL) == 0);
	CHECK(!exists("f") && has_contents("sub/g", "F"));
	write_file("h", "H");
	errno = 0;
	CHECK(renameatx_np(dirfd, "h", subfd, "g", RENAME_EXCL) == -1 && errno == EEXIST);
	CHECK(has_contents("h", "H") && has_contents("sub/g", "F"));
	CHECK(renameatx_np(dirfd, "h", subfd, "g", RENAME_SWAP) == 0);
	CHECK(has_contents("h", "F") && has_contents("sub/g", "H"));
	close(dirfd);
	close(subfd);

	// a directory moved below itself is EINVAL, with RENAME_EXCL as without (macOS 26.7.3 on APFS and on FAT)
	CHECK(mkdir(path("up"), 0700) == 0);
	errno = 0;
	CHECK(renamex_np(path("up"), path("up/down"), RENAME_EXCL) == -1 && errno == EINVAL);
	errno = 0;
	CHECK(renamex_np(path("up"), path("up/down"), 0) == -1 && errno == EINVAL);
	CHECK(exists("up") && !exists("up/down"));

	// a directory takes a free name with RENAME_EXCL
	CHECK(renamex_np(path("up"), path("up2"), RENAME_EXCL) == 0);
	CHECK(!exists("up") && exists("up2"));

	CHECK(nftw(g_dir, remove_entry, 16, FTW_DEPTH | FTW_PHYS) == 0);
	return 0;
}

int main(int argc, char** argv)
{
	run();
	if (argc > 1)
	{
		snprintf(g_dir, sizeof(g_dir), "%s/renamex-np-XXXXXX", argv[1]);
		run();
	}
	if (g_failures == 0)
		printf("PASS: renamex_np and renameatx_np\n");
	return g_failures != 0;
}
