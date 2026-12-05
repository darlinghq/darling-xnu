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

// Host test of the symbolic link limit of vchroot_expand(). See vchroot-eloop.md.

#define TEST 1
#define LINUX_AT_SYMLINK_NOFOLLOW AT_SYMLINK_NOFOLLOW
#include "../src/libsystem_kernel/emulation/src/linux_premigration/name_equivalence.c"
#define main vchroot_cli_main
#include "../src/libsystem_kernel/emulation/src/linux_premigration/vchroot_userspace.c"
#undef main

#include <ftw.h>

// links a path may follow: macOS follows 32 (MAXSYMLINKS) and fails the 33rd
#define LIMIT 32
// the kernel, and with it the openat2() fast path, follows 40
#define KERNEL_LIMIT 40
#define CHAIN 45

static int failures;
static char P[600];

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

static int rm_entry(const char* path, const struct stat* st, int type, struct FTW* ftw)
{
	(void)st; (void)type; (void)ftw;
	return remove(path);
}

// links: how many symbolic links the path follows (the last component counts when `follow`)
static void expect(const char* what, const char* path, bool follow, int links, bool through_link)
{
	for (int fast = 0; fast < 2; fast++)
	{
		struct vchroot_expand_args a;
		bool used = false;
		memset(&a, 0, sizeof(a));
		strncpy(a.path, path, sizeof(a.path) - 1);
		a.flags = follow ? VCHROOT_FOLLOW : 0;
		a.dfd = -100;
		int rv = vchroot_expand_ex(&a, fast, &used);
		int want = links > LIMIT ? -LINUX_ELOOP : 0;
		// the one documented difference: the fast path resolves a path of LIMIT + 1 to KERNEL_LIMIT links
		bool window = fast && used && rv == 0 && links > LIMIT && links <= KERNEL_LIMIT;
		// the walk alone never uses the fast path; a path without a link is the fast path's, which must engage
		bool path_ok = fast ? (used || through_link) : !used;
		if ((rv != want && !window) || !path_ok)
		{
			failures++;
			printf("FAIL %s%s: %d links, rv=%d (wanted %d), fast path %s (fast allowed: %d)\n", what, follow ? "" : " (nofollow)",
				links, rv, want, used ? "used" : "not used", fast);
		}
	}
}

static void series(const char* label, const char* component, int links_each, bool through_link)
{
	char path[4096];
	for (int n = 1; n <= 45; n++)
	{
		if (n != 1 && n < LIMIT - 1 && n != 10 && n != 20)
			continue;
		strcpy(path, "/d");
		for (int i = 0; i < n; i++)
			strcat(strcat(path, "/"), component);
		char what[96];
		snprintf(what, sizeof(what), "%d x %s", n, label);
		expect(what, path, true, n * links_each, through_link);
		// the last component is a link here and is not followed
		expect(what, path, false, (n - 1) * links_each, through_link && n > 1);
	}
}

int main(void)
{
	char tmpl[] = "/tmp/vchroot-eloop-XXXXXX";
	if (!mkdtemp(tmpl))
		die("mkdtemp");
	if (!realpath(tmpl, P))
		die(tmpl);

	mkd("/d");
	mkl("/d/self", ".");               // as Ruby.framework/.../Headers/ruby/ruby is in the macOS SDK
	mkl("/d/abs", "/d");               // an absolute link, resolved inside the prefix
	mkl("/d/up", "../d");              // a link that climbs and comes back
	mkd("/d/sub");
	mkl("/d/sub/self", ".");
	char p[1400], n[32], t[32];
	for (int i = CHAIN; i >= 1; i--)   // /d/c1 -> c2 -> ... -> c45 -> sub: link ci has CHAIN + 1 - i links
	{
		snprintf(n, sizeof(n), "/d/c%d", i);
		if (i == CHAIN)
			snprintf(t, sizeof(t), "sub");
		else
			snprintf(t, sizeof(t), "c%d", i + 1);
		mkl(n, t);
	}

	int pfd = open(P, O_RDONLY | O_DIRECTORY);
	if (pfd < 0)
		die("open prefix");
	__darling_vchroot(pfd);
	close(pfd);

	// no link: the fast path answers, nothing counted
	expect("/d/sub", "/d/sub", true, 0, false);

	series("self", "self", 1, true);
	series("abs", "abs", 1, true);
	series("up", "up", 1, true);

	// a chain of nested links: 32 resolve, the 33rd does not
	for (int i = CHAIN; i >= 1; i--)
	{
		snprintf(p, sizeof(p), "/d/c%d", i);
		expect("chain", p, true, CHAIN + 1 - i, true);
	}

	// links met one after another and nested in one path add up (link ci is a chain of CHAIN + 1 - i)
	expect("20 x self, then a chain of 12", "/d/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/c34", true,
		20 + 12, true);
	expect("20 x self, then a chain of 13", "/d/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/c33", true,
		20 + 13, true);
	expect("a chain of 13, then 20 x self", "/d/c33/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self", true,
		13 + 20, true);
	expect("a chain of 25, then 20 x self", "/d/c21/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self/self", true,
		25 + 20, true);

	if (nftw(P, rm_entry, 16, FTW_DEPTH | FTW_PHYS))
		die("remove scratch directory");
	if (failures)
	{
		printf("FAILED %d\n", failures);
		return 1;
	}
	printf("PASS vchroot symlink limit\n");
	return 0;
}
