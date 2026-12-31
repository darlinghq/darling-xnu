// Copyright (C) 2026 Lubos Dolezel
#ifndef DARLING_GUEST_MOUNT_H
#define DARLING_GUEST_MOUNT_H

#include <stdint.h>
#include <darling/emulation/conversion/stat/common.h>

//
// A guest sees a tree of paths, but /proc/self/mounts lists the host's mount points. These functions name the
// mounts the way a guest can use the names:
//  - the mount that holds the guest root is the root volume and is "/", as on macOS;
//  - a mount below the guest root keeps its guest path;
//  - any other host mount is outside the guest tree: it is named below /Volumes/SystemRoot, where the host's
//    whole tree is reachable from the guest, and it is not listed by getfsstat.
//

/**
 * The f_fsid of a volume (statfs) and the ATTR_CMN_FSID of its objects (getattrlist), from the Linux st_dev of the
 * object: val[0] is the BSD st_dev that stat reports, val[1] is 0.
 */
unsigned long long guest_mount_fsid(unsigned long long linux_dev);

/**
 * Sets f_mntonname, f_fstypename, f_mntfromname of `buf` for the mount that holds `host_path` (a host path), and f_fsid
 * to `fsid` (guest_mount_fsid() of the queried object's st_dev, which a caller holding only a descriptor takes by fstat).
 *
 * @retval `0` on success
 * @retval a negative BSD errno if the mount table or the guest root can't be read
 */
long guest_mount_describe(const char* host_path, unsigned long long fsid, struct bsd_statfs64* buf);

/**
 * The statfs of the mount that holds `host_path` (a host path): the Linux statfs converted, then described by
 * guest_mount_describe(). Every statfs-like answer for a path (statfs, getattrlist's volume attributes) is made by this.
 *
 * @retval `0` on success
 * @retval a negative BSD errno
 */
long guest_mount_statfs(const char* host_path, struct bsd_statfs64* buf);

/**
 * Writes the name of the volume that holds `host_path` (a host path) to `name`, NUL-terminated, for
 * getattrlist(ATTR_VOL_NAME): the name a FUSE file system gives in the "darling.volume.name" xattr of its root (as
 * darling-dmg does for disk images); "Macintosh HD" for the root volume, the default name of a Mac's startup volume;
 * otherwise the last component of the volume's guest path.
 *
 * @retval `0` on success
 * @retval a negative BSD errno if the mount table or the guest root can't be read
 */
long guest_mount_volume_name(const char* host_path, char* name, __SIZE_TYPE__ name_size);

// What a volume records about itself: the "darling.volume.info" xattr of the root of a FUSE file system (darling-dmg)
struct guest_volume_info
{
	uint32_t file_count;
	uint32_t folder_count;
	int64_t create_time;    // seconds since 1970
};

// Returns 1 and fills `info` when the volume that holds `host_path` records it, otherwise 0. `is_root` tells whether
// `host_path` is the volume's root.
int guest_mount_volume_info(const char* host_path, struct guest_volume_info* info, int* is_root);

/**
 * Fills `buf` with the statfs of each volume visible to the guest, the root volume first, and returns how many
 * were written (at most bufsize / sizeof(struct bsd_statfs64)). With a NULL buffer returns how many there are.
 *
 * @retval the count, or a negative BSD errno if the mount table or the guest root can't be read
 */
long guest_mount_list(struct bsd_statfs64* buf, int bufsize);

/**
 * Like guest_mount_list(), for the entries of the legacy struct statfs (the one 32-bit processes get from
 * getfsstat without 64-bit inodes); bufsize is in bytes of that structure.
 */
long guest_mount_list_legacy(struct bsd_statfs* buf, int bufsize);

/**
 * Finds a volume that guest_mount_list() leaves out (a host mount outside the guest root) by its f_fsid and writes the
 * guest path of its root to `name`. Such a volume's files are still reachable, below /Volumes/SystemRoot.
 *
 * @retval 1 if found, otherwise 0
 */
int guest_mount_find_unlisted(unsigned long long fsid, char* name, __SIZE_TYPE__ name_size);

#endif // DARLING_GUEST_MOUNT_H
