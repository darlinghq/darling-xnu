/**
 * This file is part of Darling.
 *
 * Copyright (C) 2026 Lubos Dolezel
 *
 * Darling is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Darling is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Darling.  If not, see <http://www.gnu.org/licenses/>.
 */

// Host test of vchroot_fdpath() (F_GETPATH) on unlinked files. See vchroot-fdpath-unlinked.md.

#define TEST 1
#define LINUX_AT_SYMLINK_NOFOLLOW AT_SYMLINK_NOFOLLOW
#include "../src/libsystem_kernel/emulation/src/linux_premigration/name_equivalence.c"
#define main vchroot_cli_main
#include "../src/libsystem_kernel/emulation/src/linux_premigration/vchroot_userspace.c"
#undef main

#include <ftw.h>

static int failures;
static char P[600];

static void die(const char* what)
{
	printf("FAIL setup: %s: %s\n", what, strerror(errno));
	exit(2);
}

static int rm_entry(const char* path, const struct stat* st, int type, struct FTW* ftw)
{
	(void)st; (void)type; (void)ftw;
	return remove(path);
}

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static void fdpath_is(const char* what, int fd, const char* want)
{
	char out[4096];
	struct vchroot_fdpath_args a = { .fd = fd, .path = out, .maxlen = sizeof(out) };
	int rv = vchroot_fdpath(&a);
	CHECK(rv == 0, "%s: vchroot_fdpath() = %d", what, rv);
	if (rv == 0)
		CHECK(strcmp(out, want) == 0, "%s: got \"%s\", wanted \"%s\"", what, out, want);
}

static int open_in_prefix(const char* name)
{
	char p[1400];
	snprintf(p, sizeof(p), "%s/%s", P, name);
	int fd = open(p, O_RDWR | O_CREAT, 0644);
	if (fd < 0)
		die(p);
	return fd;
}

static void path_in_prefix(char* out, const char* name)
{
	snprintf(out, 1400, "%s/%s", P, name);
}

int main(void)
{
	char tmpl[] = "/tmp/vchroot-fdpath-XXXXXX";
	if (!mkdtemp(tmpl))
		die("mkdtemp");
	if (!realpath(tmpl, P))
		die(tmpl);

	int pfd = open(P, O_RDONLY | O_DIRECTORY);
	if (pfd < 0)
		die("open prefix");
	__darling_vchroot(pfd);
	close(pfd);

	char p[1400], q[1400];

	// 1 and 2: an open file, then the same file unlinked: macOS 26.1 keeps answering the original path
	int fd = open_in_prefix("a.lock");
	fdpath_is("open file", fd, "/a.lock");
	path_in_prefix(p, "a.lock");
	if (unlink(p))
		die("unlink");
	fdpath_is("unlinked file", fd, "/a.lock");
	close(fd);

	// 3: a file whose real name ends in the suffix, still linked, keeps its full name
	fd = open_in_prefix("x (deleted)");
	fdpath_is("name ending in (deleted)", fd, "/x (deleted)");
	close(fd);

	// a file with another hard link left (st_nlink is 1, not 0) is just as unlinked under its old name
	fd = open_in_prefix("h1");
	path_in_prefix(p, "h1");
	path_in_prefix(q, "h2");
	if (link(p, q))
		die("link");
	if (unlink(p))
		die("unlink");
	fdpath_is("unlinked file with another hard link", fd, "/h1");
	close(fd);

	// 5: after rename, the new path
	fd = open_in_prefix("old");
	path_in_prefix(p, "old");
	path_in_prefix(q, "new");
	if (rename(p, q))
		die("rename");
	fdpath_is("renamed file", fd, "/new");
	close(fd);

	if (nftw(P, rm_entry, 16, FTW_DEPTH | FTW_PHYS))
		die("remove scratch directory");
	if (failures)
	{
		printf("FAILED %d\n", failures);
		return 1;
	}
	printf("PASS vchroot fdpath unlinked\n");
	return 0;
}
