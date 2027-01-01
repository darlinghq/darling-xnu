// Copyright (C) 2027 Lubos Dolezel
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The path of a volume's root has no slash at its end, whichever call gives it: getcwd(), realpath(), F_GETPATH of an open
// directory and the current directory in proc_pidinfo()'s PROC_PIDVNODEPATHINFO. getcwd(3) describes an absolute pathname,
// and POSIX says that it has no redundant slash; only the root directory itself is "/". Every mounted volume that can be
// entered is checked. In Darling one of them is the host's root, /Volumes/SystemRoot.
#include <fcntl.h>
#include <libproc.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <unistd.h>

static int failures;

static void check(const char* what, const char* volume, const char* got)
{
	const size_t n = got ? strlen(got) : 0;
	if (n && got[0] == '/' && (n == 1 ? !strcmp(volume, "/") : got[n - 1] != '/'))
		return;
	printf("FAIL: %s in %s: %s\n", what, volume, got ? got : "nothing");
	failures++;
}

static int visit(const char* volume)
{
	char path[MAXPATHLEN];
	struct proc_vnodepathinfo info;
	const int fd = open(volume, O_RDONLY | O_DIRECTORY | O_NONBLOCK);
	if (fd < 0)
		return 0;
	if (fchdir(fd))
	{
		close(fd);
		return 0;
	}
	check("getcwd", volume, getcwd(path, sizeof(path)));
	check("F_GETPATH", volume, fcntl(fd, F_GETPATH, path) == 0 ? path : NULL);
	check("realpath", volume, realpath(volume, path));
	check("realpath of .", volume, realpath(".", path));
	check("PROC_PIDVNODEPATHINFO", volume,
		proc_pidinfo(getpid(), PROC_PIDVNODEPATHINFO, 0, &info, sizeof(info)) == sizeof(info) ? info.pvi_cdir.vip_path : NULL);
	close(fd);
	return 1;
}

int main(void)
{
	struct statfs* mounts;
	const int count = getmntinfo(&mounts, MNT_NOWAIT);
	int visited = 0;
	for (int i = 0; i < count; i++)
		visited += visit(mounts[i].f_mntonname);
	visited += visit("/");
	if (access("/Volumes/SystemRoot", F_OK) == 0)
		visited += visit("/Volumes/SystemRoot") + visit("/Volumes/SystemRoot/");
	printf("%d volumes visited\n", visited);
	if (failures)
		return 1;
	printf("PASS\n");
	return 0;
}
