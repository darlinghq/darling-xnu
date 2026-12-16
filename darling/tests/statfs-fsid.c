// statfs-fsid <path>...
//
// f_fsid identifies the volume a path is on. On macOS its first value is the volume's device number, the st_dev that
// stat() reports for files on it, so two different volumes never share it. Observed on macOS 26.7.3 and 10.14.4 (both
// x86_64) for paths on APFS, HFS+ and devfs. The root directory itself on macOS 10.15+ is the exception (a firmlink
// gives it the data volume's st_dev), so the runs there leave it out.
//
// For each path (a file or directory; on a Linux host a btrfs subvolume or an overlay gives files below one mount
// point several st_dev): statfs().f_fsid.val[0] equals stat().st_dev of the path itself, fstatfs() gives the same
// f_fsid as statfs(), and getattrlist() ATTR_CMN_FSID gives the same two values as statfs() (both come from the
// volume's mnt_vfsstat.f_fsid in XNU). fstatfs() of an unlinked file works too. Each getfsstat() entry has the st_dev
// of its mount point in f_fsid.val[0]. For each pair of paths whose st_dev differ, the f_fsid differ too. Mounts
// stacked on one mount point are skipped, and so is the fstatfs check of a path that can't be opened (SKIP, with the
// errno). Prints PASS/FAIL lines; exits 0 when everything passed.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;

static void check(int ok, const char* what, const char* path)
{
	printf("%s: %s (%s)\n", ok ? "PASS" : "FAIL", what, path);
	if (!ok)
		failures++;
}

int main(int argc, char** argv)
{
	int count = argc - 1;
	struct statfs* volumes = calloc(count, sizeof(*volumes));
	struct stat* files = calloc(count, sizeof(*files));
	int listed = getfsstat(NULL, 0, MNT_NOWAIT);
	struct statfs* list = calloc(listed > 0 ? listed : 1, sizeof(*list));

	listed = getfsstat(list, listed * (int) sizeof(*list), MNT_NOWAIT);
	if (listed <= 0)
		check(0, "getfsstat lists the mounts", "");

	for (int i = 0; i < count; i++)
	{
		const char* path = argv[i + 1];
		struct statfs viaFd;
		int fd;
		char what[200];

		if (statfs(path, &volumes[i]) != 0 || stat(path, &files[i]) != 0)
		{
			perror(path);
			failures++;
			continue;
		}
		snprintf(what, sizeof(what), "f_fsid.val[0] %#x is st_dev %#x", volumes[i].f_fsid.val[0], files[i].st_dev);
		check(volumes[i].f_fsid.val[0] == (int32_t) files[i].st_dev, what, path);

		struct
		{
			uint32_t length;
			fsid_t fsid;
		} __attribute__((packed)) attrs;
		struct attrlist request = { .bitmapcount = ATTR_BIT_MAP_COUNT, .commonattr = ATTR_CMN_FSID };

		check(getattrlist(path, &request, &attrs, sizeof(attrs), 0) == 0
			&& attrs.fsid.val[0] == (int32_t) files[i].st_dev && attrs.fsid.val[0] == volumes[i].f_fsid.val[0]
			&& attrs.fsid.val[1] == volumes[i].f_fsid.val[1], "ATTR_CMN_FSID is the f_fsid of statfs", path);

		fd = open(path, O_RDONLY);
		if (fd < 0)
			printf("SKIP: fstatfs gives the same f_fsid (%s): open failed: %s\n", path, strerror(errno));
		else
			check(fstatfs(fd, &viaFd) == 0
				&& memcmp(&viaFd.f_fsid, &volumes[i].f_fsid, sizeof(fsid_t)) == 0, "fstatfs gives the same f_fsid", path);
		if (fd >= 0)
			close(fd);
	}

	for (int j = 0; j < listed; j++)
	{
		struct stat mount;
		int stacked = 0;

		// mounts stacked on one mount point can't be told apart by that path
		for (int k = 0; k < listed; k++)
			stacked += strcmp(list[j].f_mntonname, list[k].f_mntonname) == 0;
		if (stacked > 1)
			continue;
		check(stat(list[j].f_mntonname, &mount) == 0 && list[j].f_fsid.val[0] == (int32_t) mount.st_dev,
			"the mount list entry has the st_dev of its mount point", list[j].f_mntonname);
	}

	for (int i = 0; i < count; i++)
	{
		for (int j = i + 1; j < count; j++)
		{
			char pair[2100];

			if (files[i].st_dev == files[j].st_dev)
				continue;
			snprintf(pair, sizeof(pair), "%s and %s", argv[i + 1], argv[j + 1]);
			check(memcmp(&volumes[i].f_fsid, &volumes[j].f_fsid, sizeof(fsid_t)) != 0,
				"different devices have different f_fsid", pair);
		}
	}

	// an unlinked file is still an open object: fstatfs works on it and gives the f_fsid of its st_dev
	{
		char name[] = "/tmp/statfs-fsid-XXXXXX";
		int fd = mkstemp(name);
		struct statfs unlinked;
		struct stat unlinkedStat;

		if (fd < 0 || unlink(name) != 0)
		{
			perror(name);
			failures++;
		}
		else
		{
			check(fstatfs(fd, &unlinked) == 0 && fstat(fd, &unlinkedStat) == 0
				&& unlinked.f_fsid.val[0] == (int32_t) unlinkedStat.st_dev, "fstatfs of an unlinked file has its st_dev", name);
		}
		if (fd >= 0)
			close(fd);
	}

	free(list);
	free(files);
	free(volumes);
	return failures != 0;
}
