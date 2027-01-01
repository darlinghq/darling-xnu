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

// Host test: vchroot_expand() must not follow the `type:[inode]` links of /proc/<pid>/fd, inside a prefix as outside
// it (darlinghq/darling#701). Run with run-vchroot-proc-magic-link.sh.

#define TEST 1
#define LINUX_AT_SYMLINK_NOFOLLOW AT_SYMLINK_NOFOLLOW
#include "../src/libsystem_kernel/emulation/src/linux_premigration/name_equivalence.c"
#define main vchroot_cli_main
#include "../src/libsystem_kernel/emulation/src/linux_premigration/vchroot_userspace.c"
#undef main

#include <ftw.h>

static int failures;
static char P[600];
static char H[608]; // a host directory outside the prefix, whose name only starts like the prefix's

static void die(const char* what)
{
	printf("FAIL setup: %s: %s\n", what, strerror(errno));
	exit(2);
}

static void mkd(const char* rel)
{
	char p[1400];
	snprintf(p, sizeof(p), "%s%s", P, rel);
	if (mkdir(p, 0755))
		die(p);
}

static void mkl(const char* rel, const char* target)
{
	char p[1400];
	snprintf(p, sizeof(p), "%s%s", P, rel);
	if (symlink(target, p))
		die(p);
}

static void mkf(const char* rel)
{
	char p[1400];
	snprintf(p, sizeof(p), "%s%s", P, rel);
	int fd = open(p, O_CREAT | O_WRONLY, 0644);
	if (fd < 0)
		die(p);
	close(fd);
}

// a link to the host path of `rel` in the prefix
static void mklh(const char* rel, const char* target_rel)
{
	char p[1400];
	snprintf(p, sizeof(p), "%s%s", P, target_rel);
	mkl(rel, p);
}

static int rm_entry(const char* path, const struct stat* st, int type, struct FTW* ftw)
{
	(void)st; (void)type; (void)ftw;
	return remove(path);
}

// expand `path` (relative to `dfd`) with the fast path both allowed and not; the Linux path must be `want`
static void expect(const char* path, int dfd, const char* want)
{
	for (int fast = 0; fast < 2; fast++)
	{
		struct vchroot_expand_args a;
		memset(&a, 0, sizeof(a));
		strncpy(a.path, path, sizeof(a.path) - 1);
		a.flags = VCHROOT_FOLLOW;
		a.dfd = dfd;
		int rv = vchroot_expand_ex(&a, fast, NULL);
		if (rv != 0 || strcmp(a.path, want) != 0)
		{
			failures++;
			printf("FAIL %s (fast allowed: %d): rv=%d, got \"%s\", wanted \"%s\"\n", path, fast, rv, a.path, want);
		}
	}
}

static void expect_in_prefix(const char* path, const char* want_rel)
{
	char want[1400];
	snprintf(want, sizeof(want), "%s%s", P, want_rel);
	expect(path, -100, want);
}

int main(void)
{
	const char* tmp = getenv("TMPDIR");
	char tmpl[500];
	snprintf(tmpl, sizeof(tmpl), "%s/vchroot-proc-XXXXXX", tmp ? tmp : "/tmp");
	if (!mkdtemp(tmpl))
		die("mkdtemp");
	if (!realpath(tmpl, P))
		die(tmpl);

	// a stand-in for the /proc bind mount of a prefix, with links as the kernel words them
	mkd("/proc");
	mkd("/proc/1");
	mkd("/proc/1/fd");
	mkl("/proc/1/fd/1", "pipe:[1]");
	mkl("/proc/1/fd/2", "socket:[2]");
	mkl("/proc/1/fd/3", "anon_inode:[eventfd]");
	mkd("/proc/1/real");
	mkl("/proc/1/link", "real");
	mkd("/dev");
	mkl("/dev/stdout", "/proc/1/fd/1"); // as a prefix's /dev/stdout leads to /proc/self/fd/1
	mkd("/procfoo");
	mkl("/procfoo/x", "pipe:[1]");
	mkd("/Volumes");
	mkd("/Volumes/SystemRoot");

	// links whose target is a host path, as the kernel words fd, cwd, exe and root
	char p[1400];
	mkd("/tmpd");
	mkf("/tmpd/file");
	snprintf(H, sizeof(H), "%sx", P);
	if (mkdir(H, 0755))
		die(H);
	mklh("/proc/1/fd/4", "/tmpd");
	mklh("/proc/1/fd/5", "/tmpd/file");
	mklh("/proc/1/fd/6", "/tmpd/gone (deleted)");
	mklh("/proc/1/fd/7", "");
	mkd("/locked");
	mkf("/locked/file");
	mklh("/proc/1/fd/8", "/locked/file");
	snprintf(p, sizeof(p), "%s/locked", P);
	if (chmod(p, 0))
		die(p);
	mklh("/proc/1/cwd", "/tmpd");
	mklh("/proc/1/exe", "/tmpd/file");
	mkl("/proc/1/root", "/");
	mkl("/proc/1/hostcwd", H);
	mkl("/proc/1/alias", "/proc/1/real");
	mkl("/dev/out", "/proc/1/fd/5");
	mkl("/dev/dir", "/proc/1/cwd");
	mkl("/proc/self", "1");
	mkl("/proc/mounts", "self/mounts");
	mkf("/proc/1/mounts");

	int pfd = open(P, O_RDONLY | O_DIRECTORY);
	if (pfd < 0)
		die("open prefix");
	__darling_vchroot(pfd);
	close(pfd);

	expect_in_prefix("/proc/1/fd/1", "/proc/1/fd/1");
	expect_in_prefix("/proc/1/fd/2", "/proc/1/fd/2");
	expect_in_prefix("/proc/1/fd/3", "/proc/1/fd/3");
	expect_in_prefix("/dev/stdout", "/proc/1/fd/1");

	// a target that still is what the link leads to gives the file's own path
	expect_in_prefix("/proc/1/fd/4", "/tmpd");
	expect_in_prefix("/proc/1/fd/5", "/tmpd/file");
	expect_in_prefix("/proc/1/fd/7", "");
	expect_in_prefix("/proc/1/cwd", "/tmpd");
	expect_in_prefix("/proc/1/exe", "/tmpd/file");
	expect_in_prefix("/dev/out", "/tmpd/file");
	// one that is gone or cannot be inspected leaves the link to the kernel
	expect_in_prefix("/proc/1/fd/6", "/proc/1/fd/6");
	if (geteuid() != 0)
		expect_in_prefix("/proc/1/fd/8", "/proc/1/fd/8");

	// in the middle of a path the walk goes on from the target, also upwards
	expect_in_prefix("/proc/1/fd/4/file", "/tmpd/file");
	expect_in_prefix("/proc/1/cwd/file", "/tmpd/file");
	expect_in_prefix("/proc/1/fd/4/..", "");
	expect_in_prefix("/proc/1/cwd/..", "");
	expect_in_prefix("/proc/1/fd/7/tmpd", "/tmpd");
	// also when the middle of the path is reached through another link
	expect_in_prefix("/dev/dir/..", "");
	// the root link is the guest's root
	expect_in_prefix("/proc/1/root", "");
	expect_in_prefix("/proc/1/root/tmpd/file", "/tmpd/file");
	// a target outside the prefix stays a host path
	expect("/proc/1/hostcwd", -100, H);
	char want[1400];
	snprintf(want, sizeof(want), "%s/sub", H);
	expect("/proc/1/hostcwd/sub", -100, want);

	// procfs's own links are followed
	expect_in_prefix("/proc/self/fd/1", "/proc/1/fd/1");
	expect_in_prefix("/proc/mounts", "/proc/1/mounts");
	expect_in_prefix("/proc/1/alias", "/proc/1/real");

	snprintf(p, sizeof(p), "%s/proc/1/fd", P);
	int dfd = open(p, O_RDONLY | O_DIRECTORY);
	if (dfd < 0)
		die(p);
	snprintf(want, sizeof(want), "%s/proc/1/fd/1", P);
	expect("1", dfd, want);
	close(dfd);

	// an ordinary link under /proc is still followed
	expect_in_prefix("/proc/1/link", "/proc/1/real");
	// "/procfoo" is not under /proc: the link is an ordinary relative one there
	expect_in_prefix("/procfoo/x", "/procfoo/pipe:[1]");

	// empty current root (the host's real /proc, reached through /Volumes/SystemRoot), with the kernel's own links: a
	// pipe, live files in and outside the prefix, a deleted and a replaced file, and cwd in the middle of a path
	int fds[2];
	if (pipe(fds))
		die("pipe");
	char path[128];
	snprintf(path, sizeof(path), "/Volumes/SystemRoot/proc/%d/fd/%d", (int)getpid(), fds[0]);
	expect(path, -100, path + sizeof("/Volumes/SystemRoot") - 1);

	snprintf(p, sizeof(p), "%s/tmpd/file", P);
	int live = open(p, O_RDONLY);
	if (live < 0)
		die(p);
	snprintf(path, sizeof(path), "/Volumes/SystemRoot/proc/%d/fd/%d", (int)getpid(), live);
	expect(path, -100, p);

	snprintf(p, sizeof(p), "%s/outside", H);
	int outside = open(p, O_RDWR | O_CREAT, 0644);
	if (outside < 0)
		die(p);
	snprintf(path, sizeof(path), "/Volumes/SystemRoot/proc/%d/fd/%d", (int)getpid(), outside);
	expect(path, -100, p);
	if (unlink(p))
		die(p);
	expect(path, -100, path + sizeof("/Volumes/SystemRoot") - 1);
	// another file now has the very name the link reports
	strcat(p, " (deleted)");
	int other = open(p, O_RDWR | O_CREAT, 0644);
	if (other < 0)
		die(p);
	expect(path, -100, path + sizeof("/Volumes/SystemRoot") - 1);
	if (unlink(p))
		die(p);

	snprintf(p, sizeof(p), "%s/tmpd", P);
	if (chdir(p))
		die(p);
	snprintf(path, sizeof(path), "/Volumes/SystemRoot/proc/%d/cwd/..", (int)getpid());
	expect(path, -100, P);
	if (chdir("/"))
		die("chdir /");

	snprintf(p, sizeof(p), "%s/locked", P);
	if (chmod(p, 0755) || rmdir(H) || nftw(P, rm_entry, 16, FTW_DEPTH | FTW_PHYS))
		die("remove scratch directory");
	if (failures)
	{
		printf("FAILED %d\n", failures);
		return 1;
	}
	printf("PASS vchroot /proc magic links\n");
	return 0;
}
