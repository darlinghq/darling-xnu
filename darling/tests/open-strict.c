// O_NOFOLLOW_ANY, O_RESOLVE_BENEATH, O_SEARCH/O_EXEC and the matching AT_ flags. Run as an ordinary user, in Darling
// and on macOS; see open-strict-host.md for the host test of the same code.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/xattr.h>
#include <unistd.h>

#ifndef O_NOFOLLOW_ANY
#define O_NOFOLLOW_ANY 0x20000000
#endif
#ifndef O_RESOLVE_BENEATH
#define O_RESOLVE_BENEATH 0x00001000
#endif
#ifndef O_SEARCH
#define O_EXEC 0x40000000
#define O_SEARCH (O_EXEC | O_DIRECTORY)
#endif
#ifndef AT_SYMLINK_NOFOLLOW_ANY
#define AT_SYMLINK_NOFOLLOW_ANY 0x0800
#endif
#ifndef AT_RESOLVE_BENEATH
#define AT_RESOLVE_BENEATH 0x2000
#endif
#ifndef ENOTCAPABLE
#define ENOTCAPABLE 107
#endif

static int failures;

// want 0: success, else that errno
static void expect(int line, const char* what, int result, int want)
{
	int got = result < 0 ? errno : 0;
	if (got != want)
	{
		printf("FAIL line %d: %s: errno %d, want %d\n", line, what, got, want);
		failures++;
	}
	if (result > 2)
		close(result);
}
#define OPEN(dfd, path, flags, want) expect(__LINE__, path, openat(dfd, path, flags, 0644), want)
#define CALL(expr, want) expect(__LINE__, #expr, expr, want)

int main(void)
{
	char tmpl[] = "/tmp/open-strict-XXXXXX";
	char root[MAXPATHLEN], path[MAXPATHLEN + 32];
	// /tmp is itself a link to private/tmp, which O_NOFOLLOW_ANY refuses
	if (!mkdtemp(tmpl) || !realpath(tmpl, root) || chdir(root))
	{
		perror("setup");
		return 2;
	}
	if (mkdir("d", 0755) || mkdir("d/sub", 0755) || mkdir("d/search", 0755) || close(open("d/file", O_CREAT, 0644)) ||
		close(open("d/sub/file", O_CREAT, 0644)) || close(open("d/search/file", O_CREAT, 0644)) ||
		symlink("file", "d/last") || symlink("sub", "d/mid") || symlink("../d/file", "d/up") ||
		symlink("nowhere", "d/dangling") || chmod("d/search", 0111))
	{
		perror("setup");
		return 2;
	}
	int d = open("d", O_RDONLY | O_DIRECTORY);

	// Darling shows these host directories through links of its own, which are not links to the guest
	OPEN(AT_FDCWD, "/dev/null", O_NOFOLLOW_ANY, 0);
	snprintf(path, sizeof(path), "/private/tmp/%s/d/sub/file", strrchr(root, '/') + 1);
	OPEN(AT_FDCWD, path, O_NOFOLLOW_ANY, 0);
	// a path as F_GETPATH reports it, for a file in the home directory's file system
	int known = open(getenv("HOME") ? getenv("HOME") : "/", O_RDONLY);
	char reported[MAXPATHLEN];
	CALL(fcntl(known, F_GETPATH, reported), 0);
	OPEN(AT_FDCWD, reported, O_RDONLY | O_NOFOLLOW_ANY, 0);
	close(known);

	OPEN(d, "sub/file", O_NOFOLLOW_ANY, 0);
	snprintf(path, sizeof(path), "%s/d/sub/file", root);
	OPEN(AT_FDCWD, path, O_NOFOLLOW_ANY, 0);
	snprintf(path, sizeof(path), "%s/d/mid/file", root);
	OPEN(AT_FDCWD, path, O_NOFOLLOW_ANY, ELOOP);
	OPEN(d, "last", O_NOFOLLOW_ANY, ELOOP);
	OPEN(d, "mid/file", O_NOFOLLOW_ANY, ELOOP);
	OPEN(d, "MID/file", O_NOFOLLOW_ANY, ELOOP); // on a case-insensitive volume
	OPEN(d, "last", O_NOFOLLOW_ANY | O_SYMLINK, 0);
	OPEN(d, "last", O_NOFOLLOW_ANY | O_NOFOLLOW, EINVAL);
	OPEN(d, "sub/new", O_WRONLY | O_CREAT | O_NOFOLLOW_ANY, 0);
	OPEN(d, "dangling", O_WRONLY | O_CREAT | O_NOFOLLOW_ANY, ELOOP);
	OPEN(d, "dangling", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW_ANY, EEXIST);

	OPEN(d, "sub/../file", O_RESOLVE_BENEATH, 0);
	OPEN(d, "mid/file", O_RESOLVE_BENEATH, 0);
	OPEN(d, "../d/file", O_RESOLVE_BENEATH, ENOTCAPABLE);
	OPEN(d, "up", O_RESOLVE_BENEATH, ENOTCAPABLE);
	snprintf(path, sizeof(path), "%s/d/file", root);
	OPEN(d, path, O_RESOLVE_BENEATH, ENOTCAPABLE);

	struct stat st;
	CALL(fstatat(d, "sub/file", &st, AT_SYMLINK_NOFOLLOW_ANY | AT_RESOLVE_BENEATH), 0);
	CALL(fstatat(d, "mid/file", &st, AT_SYMLINK_NOFOLLOW_ANY), ELOOP);
	CALL(fstatat(d, "last", &st, AT_SYMLINK_NOFOLLOW_ANY), 0); // the link itself
	CALL(fstatat(d, "up", &st, AT_RESOLVE_BENEATH), ENOTCAPABLE);
	CALL(faccessat(d, "mid/file", F_OK, AT_SYMLINK_NOFOLLOW_ANY), ELOOP);
	CALL(fchmodat(d, "up", 0644, AT_RESOLVE_BENEATH), ENOTCAPABLE);
	CALL(linkat(d, "mid/file", d, "linked", AT_SYMLINK_NOFOLLOW_ANY), ELOOP);
	CALL(linkat(d, "sub/file", d, "linked", AT_SYMLINK_NOFOLLOW_ANY | AT_RESOLVE_BENEATH), 0);
	CALL(unlinkat(d, "mid/file", AT_SYMLINK_NOFOLLOW_ANY), ELOOP);
	CALL(unlinkat(d, "linked", AT_SYMLINK_NOFOLLOW_ANY | AT_RESOLVE_BENEATH), 0);

	int s = open("d/search", O_SEARCH);
	expect(__LINE__, "O_SEARCH", s < 0 ? -1 : 0, 0);
	if (s >= 0)
	{
		char buf[MAXPATHLEN];
		CALL(fstat(s, &st), 0);
		OPEN(s, "file", O_RDONLY, 0);
		CALL(fstatat(s, "file", &st, 0), 0);
		CALL(fcntl(s, F_GETPATH, buf), 0);
		CALL(fchdir(s), 0);
		DIR* dir = fdopendir(s);
		errno = 0;
		if (dir && readdir(dir))
		{
			printf("FAIL: an O_SEARCH directory could be read\n");
			failures++;
		}
		dir ? closedir(dir) : close(s);
		if (chdir(root))
			return 2;
	}
	CALL(open("d/search", O_RDONLY), EACCES);
	CALL(open("d/file", O_SEARCH), ENOTDIR);
	CALL(open("d/file", O_EXEC), EACCES);
	CALL(open("d/sub", O_EXEC), EISDIR);
	CALL(mkfifo("d/fifo", 0755), 0);
	CALL(open("d/fifo", O_EXEC), EACCES);
	CALL(open("d/made", O_EXEC | O_CREAT, 0644), 0);
	CALL(open("d/made", O_EXEC | O_TRUNC), 0);

	int r = open("d/sub", O_SEARCH);
	expect(__LINE__, "O_SEARCH on a readable directory", r < 0 ? -1 : 0, 0);
	if (r >= 0)
	{
		char value[16];
		struct timeval times[2] = {{0, 0}, {0, 0}};
		CALL(fchmod(r, 0755), 0);
		CALL(fsync(r), 0);
		CALL(fgetxattr(r, "org.darlinghq.absent", value, sizeof(value), 0, 0), ENOATTR);
		CALL(futimes(r, times), 0);
		CALL(dup(r), 0);
		close(r);
	}

	chmod("d/search", 0755);
	const char* files[] = {"d/search/file", "d/sub/file", "d/sub/new", "d/file", "d/last", "d/mid", "d/up", "d/dangling", "d/fifo", "d/made"};
	for (unsigned i = 0; i < sizeof(files) / sizeof(files[0]); i++)
		unlink(files[i]);
	rmdir("d/search");
	rmdir("d/sub");
	rmdir("d");
	chdir("/");
	rmdir(root);
	printf(failures ? "FAILED %d\n" : "PASS open strict\n", failures);
	return failures != 0;
}
