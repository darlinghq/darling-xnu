#include <stddef.h>
#include <stdint.h>
#include <sys/errno.h>
#include <sys/stat.h>

#include <darling/emulation/xnu_syscall/bsd/helper/xattr/rsrc_fork.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/conversion/dirent/getdirentries.h>
#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/conversion/stat/dev.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/bsdflags.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/xnu_syscall/bsd/impl/dirent/getdirentries.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/dup.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/helper/stat/guest_mount.h>
#include <darling/emulation/xnu_syscall/bsd/helper/stat/id_paths.h>
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/xattr_store.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/protection_class.h>
#include <darling/emulation/common/xsym.h>

#define ATTR_BIT_MAP_COUNT 5

#define COMMON_SUPPORTED (ATTR_CMN_FNDRINFO | ATTR_CMN_OBJTAG | 0x00000001 | 0x00000002 | 0x00000004 | \
	0x00000008 | ATTR_CMN_OBJID | 0x00000200 | 0x00000400 | 0x00000800 | 0x00001000 | \
	0x00008000 | 0x00010000 | 0x00020000 | 0x00040000 | \
	0x00200000 | 0x02000000 | ATTR_CMN_PARENTID | 0x08000000 | ATTR_CMN_DATA_PROTECT_FLAGS | \
	ATTR_CMN_OBJPERMANENTID | ATTR_CMN_PAROBJID | ATTR_CMN_SCRIPT | ATTR_CMN_EXTENDED_SECURITY | \
	ATTR_CMN_UUID | ATTR_CMN_GRPUUID)
// Attributes that are answered without ENOTSUP but never have a value here (Linux keeps no backup time, and no time of
// arrival in a directory): they are packed as zero and left out of ATTR_CMN_RETURNED_ATTRS.
#define COMMON_NO_VALUE (ATTR_CMN_BKUPTIME | ATTR_CMN_ADDEDTIME)
// bsd/sys/attr.h. ATTR_VOL_VALIDMASK is 0xF0FFFFFF; the bits between 0x00800000 and 0x10000000 are not attributes.
#define ATTR_VOL_FSTYPE 0x00000001
#define ATTR_VOL_SIZE 0x00000004
#define ATTR_VOL_SPACEFREE 0x00000008
#define ATTR_VOL_SPACEAVAIL 0x00000010
#define ATTR_VOL_MINALLOCATION 0x00000020
#define ATTR_VOL_IOBLOCKSIZE 0x00000080
#define ATTR_VOL_FILECOUNT 0x00000200
#define ATTR_VOL_DIRCOUNT 0x00000400
#define ATTR_VOL_MOUNTPOINT 0x00001000
#define ATTR_VOL_NAME 0x00002000
#define ATTR_VOL_MOUNTFLAGS 0x00004000
#define ATTR_VOL_MOUNTEDDEVICE 0x00008000
#define ATTR_VOL_CAPABILITIES 0x00020000
#define ATTR_VOL_UUID 0x00040000
#define ATTR_VOL_MOUNTEXTFLAGS 0x00080000
#define ATTR_VOL_FSTYPENAME 0x00100000
#define ATTR_VOL_FSSUBTYPE 0x00200000
#define ATTR_VOL_OWNER 0x00400000
#define ATTR_VOL_SPACEUSED 0x00800000
#define ATTR_VOL_ATTRIBUTES 0x40000000
#define ATTR_VOL_INFO 0x80000000
#define ATTR_VOL_VALIDMASK 0xF0FFFFFFU
// What statfs reports for the volume that holds the object, and what these attributes are to the same volume:
// ATTR_VOL_FSTYPE is f_type, MOUNTPOINT f_mntonname, MOUNTFLAGS f_flags, MOUNTEDDEVICE f_mntfromname, MOUNTEXTFLAGS the
// extended flags (none are kept: 0), FSTYPENAME f_fstypename, FSSUBTYPE f_fssubtype and OWNER f_owner. The sizes are
// in bytes: SIZE is f_blocks, SPACEFREE f_bfree and SPACEAVAIL f_bavail (what a user may take), each times f_bsize;
// SPACEUSED is SIZE less SPACEFREE; MINALLOCATION is the allocation unit f_bsize; IOBLOCKSIZE is f_iosize.
#define VOLUME_STATFS_ATTRS (ATTR_VOL_FSTYPE | ATTR_VOL_SIZE | ATTR_VOL_SPACEFREE | ATTR_VOL_SPACEAVAIL | \
	ATTR_VOL_MINALLOCATION | ATTR_VOL_IOBLOCKSIZE | ATTR_VOL_MOUNTPOINT | ATTR_VOL_MOUNTFLAGS | \
	ATTR_VOL_MOUNTEDDEVICE | ATTR_VOL_MOUNTEXTFLAGS | ATTR_VOL_FSTYPENAME | ATTR_VOL_FSSUBTYPE | ATTR_VOL_OWNER | \
	ATTR_VOL_SPACEUSED)
// answered only for a volume that records them (guest_mount_volume_info), so not claimed by ATTR_VOL_ATTRIBUTES
#define VOLUME_COUNT_ATTRS (ATTR_VOL_FILECOUNT | ATTR_VOL_DIRCOUNT)
#define VOLUME_SUPPORTED (VOLUME_STATFS_ATTRS | ATTR_VOL_NAME | ATTR_VOL_CAPABILITIES | ATTR_VOL_UUID | ATTR_VOL_ATTRIBUTES | ATTR_VOL_INFO | VOLUME_COUNT_ATTRS)
// the volume attributes that are strings (an attrreference_t in the fixed part, the text in the variable part)
#define VOLUME_STRING_ATTRS (ATTR_VOL_MOUNTPOINT | ATTR_VOL_NAME | ATTR_VOL_MOUNTEDDEVICE | ATTR_VOL_FSTYPENAME)
#define DIR_SUPPORTED (ATTR_DIR_ENTRYCOUNT)
#define DIR_SUPPORTED_ALL (DIR_SUPPORTED | 0x00000001 | 0x00000004 | ATTR_DIR_ALLOCSIZE | ATTR_DIR_IOBLOCKSIZE | \
	ATTR_DIR_DATALENGTH)
#define FILE_SUPPORTED (ATTR_FILE_RSRCLENGTH | ATTR_FILE_RSRCALLOCSIZE)
#define FILE_SUPPORTED_ALL (FILE_SUPPORTED | 0x00000001 | ATTR_FILE_TOTALSIZE | ATTR_FILE_ALLOCSIZE | \
	ATTR_FILE_IOBLOCKSIZE | ATTR_FILE_DEVTYPE | 0x00000200 | 0x00000400)
#define FORK_SUPPORTED 0
// Not answered: ATTR_CMNEXT_PRIVATESIZE, CLONEID and EXT_FLAGS, as the host does not say which blocks a clone shares.
#define EXTENDED_SUPPORTED (ATTR_CMNEXT_RELPATH | ATTR_CMNEXT_LINKID | ATTR_CMNEXT_NOFIRMLINKPATH | 0x00000040 | \
	ATTR_CMNEXT_REALFSID | ATTR_CMNEXT_RECURSIVE_GENCOUNT)

#define ATTR_CMN_NAME 0x00000001
#define ATTR_CMN_OBJTYPE 0x00000008
#define ATTR_CMN_FNDRINFO 0x4000
#define ATTR_FILE_TOTALSIZE 0x00000002
#define ATTR_FILE_ALLOCSIZE 0x00000004
#define ATTR_FILE_IOBLOCKSIZE 0x00000008
#define ATTR_FILE_RSRCLENGTH 0x1000
#define ATTR_FILE_RSRCALLOCSIZE 0x2000
#define ATTR_CMN_OBJTAG 0x00000010
#define ATTR_CMN_RETURNED_ATTRS 0x80000000
#define ATTR_CMN_ERROR 0x20000000
#define ATTR_CMN_OBJID 0x00000020
#define ATTR_CMN_OBJPERMANENTID 0x00000040
#define ATTR_CMN_PAROBJID 0x00000080
#define ATTR_CMN_SCRIPT 0x00000100
#define ATTR_CMN_BKUPTIME 0x00002000
#define ATTR_CMN_EXTENDED_SECURITY 0x00400000
#define ATTR_CMN_UUID 0x00800000
#define ATTR_CMN_GRPUUID 0x01000000
#define ATTR_CMN_PARENTID 0x04000000
#define ATTR_CMN_ADDEDTIME 0x10000000
// DEVID, FSID, OBJID, OBJPERMANENTID, FILEID and PARENTID: what names an object to fsgetpath()
#define ATTR_CMN_IDS (0x00000002 | 0x00000004 | ATTR_CMN_OBJID | ATTR_CMN_OBJPERMANENTID | ATTR_CMN_PAROBJID | \
	0x02000000 | ATTR_CMN_PARENTID)
#define ATTR_CMN_DATA_PROTECT_FLAGS 0x40000000
#define ATTR_DIR_ENTRYCOUNT 0x00000002
#define ATTR_DIR_ALLOCSIZE 0x00000008
#define ATTR_DIR_IOBLOCKSIZE 0x00000010
#define ATTR_DIR_DATALENGTH 0x00000020
#define ATTR_FILE_DEVTYPE 0x00000020
#define ATTR_CMNEXT_RELPATH 0x00000004
#define ATTR_CMNEXT_LINKID 0x00000010
#define ATTR_CMNEXT_NOFIRMLINKPATH 0x00000020
#define ATTR_CMNEXT_REALFSID 0x00000080
#define ATTR_CMNEXT_RECURSIVE_GENCOUNT 0x00000400
#define ATTR_CMNEXT_PATHS (ATTR_CMNEXT_RELPATH | ATTR_CMNEXT_NOFIRMLINKPATH)
// the value File Manager text encodings give Unicode, getattrlist(2): what a file system without encodings returns
#define TEXT_ENCODING_MAC_UNICODE 0x7e

// bsd/sys/attr.h. These are the subset of ATTR_VOL_CAPABILITIES bits backed by
// real emulation behavior. CLONE follows clonefileat()/fclonefileat() through
// Linux FICLONE, ALLOCATE follows F_PREALLOCATE through fallocate(), and the
// rename variants follow renameatx_np() through renameat2(). An individual
// host filesystem can still reject an operation with ENOTSUP.
#define VOL_CAP_FMT_PERSISTENTOBJECTIDS 0x00000001
#define VOL_CAP_FMT_SYMBOLICLINKS       0x00000002
#define VOL_CAP_FMT_HARDLINKS           0x00000004
#define VOL_CAP_FMT_SPARSE_FILES        0x00000040
#define VOL_CAP_FMT_CASE_SENSITIVE      0x00000100
#define VOL_CAP_FMT_CASE_PRESERVING     0x00000200
#define VOL_CAP_FMT_FAST_STATFS         0x00000400
#define VOL_CAP_FMT_2TB_FILESIZE        0x00000800
#define VOL_CAP_FMT_PATH_FROM_ID        0x00004000
#define VOL_CAP_FMT_64BIT_OBJECT_IDS    0x00020000
#define VOL_CAP_INT_ATTRLIST            0x00000002
#define VOL_CAP_INT_ALLOCATE            0x00000040
#define VOL_CAP_INT_ADVLOCK             0x00000100
#define VOL_CAP_INT_FLOCK               0x00000200
#define VOL_CAP_INT_USERACCESS          0x00000800
#define VOL_CAP_INT_EXTENDED_ATTR       0x00004000
#define VOL_CAP_INT_CLONE               0x00010000
#define VOL_CAP_INT_RENAME_SWAP         0x00040000
#define VOL_CAP_INT_RENAME_EXCL         0x00080000

extern int strcmp(const char* a, const char* b);
extern int strncmp(const char*, const char*, __SIZE_TYPE__);

// Fills the eight words of struct vol_capabilities_attr: capabilities[4] and
// valid[4]. Only bits we actually answer are marked valid.
// PATH_FROM_ID: fsgetpath() and openbyid_np() find an object by its volume and object ID on every volume (fsgetpath.c,
// with the limits described there), so every volume reports it, as APFS and HFS Plus volumes do on macOS.
// Test: darling/tests/getattrlist-volume-path-from-id.c
static void volume_capabilities(uint32_t caps[8], const char* fstype)
{
	uint32_t format = VOL_CAP_FMT_SPARSE_FILES | VOL_CAP_FMT_CASE_SENSITIVE |
		VOL_CAP_FMT_CASE_PRESERVING | VOL_CAP_FMT_FAST_STATFS |
		VOL_CAP_FMT_2TB_FILESIZE | VOL_CAP_FMT_64BIT_OBJECT_IDS | VOL_CAP_FMT_PATH_FROM_ID;
	uint32_t interfaces = VOL_CAP_INT_ATTRLIST | VOL_CAP_INT_ALLOCATE | VOL_CAP_INT_ADVLOCK |
		VOL_CAP_INT_FLOCK | VOL_CAP_INT_USERACCESS | VOL_CAP_INT_EXTENDED_ATTR |
		VOL_CAP_INT_CLONE | VOL_CAP_INT_RENAME_SWAP | VOL_CAP_INT_RENAME_EXCL;

	// the object IDs (inode numbers), symbolic and hard links of an APFS or HFS+ volume
	if (strcmp(fstype, "apfs") == 0 || strcmp(fstype, "hfs") == 0)
		format |= VOL_CAP_FMT_PERSISTENTOBJECTIDS | VOL_CAP_FMT_SYMBOLICLINKS | VOL_CAP_FMT_HARDLINKS;

	caps[0] = format;
	caps[1] = interfaces;
	caps[2] = caps[3] = 0;
	caps[4] = format;
	caps[5] = interfaces;
	caps[6] = caps[7] = 0;
}

#define XATTR_FINDER_INFO "user.com.apple.FinderInfo"
#define XATTR_RESOURCE_FORK "user.com.apple.ResourceFork"

#define FSOPT_NOFOLLOW 1
#define FSOPT_REPORT_FULLSIZE 4
#define FSOPT_PACK_INVAL_ATTRS 0x08
#define FSOPT_ATTR_CMN_EXTENDED 0x20

#define VT_HFS 16

#define min(a,b) (((a) < (b)) ? (a) : (b))

struct attr_width {
	uint32_t bit;
	uint8_t width;
};

static void attribute_pack_support(uint32_t* attributes)
{
	attributes[0] = COMMON_SUPPORTED | ATTR_CMN_RETURNED_ATTRS;
	attributes[1] = VOLUME_SUPPORTED & ~VOLUME_COUNT_ATTRS;
	attributes[2] = DIR_SUPPORTED_ALL;
	attributes[3] = FILE_SUPPORTED_ALL;
	attributes[4] = EXTENDED_SUPPORTED;
	// Native claims are limited to direct stat-backed values. Enumeration,
	// path/permission computation, fallback values and generated support
	// structures are implemented by the bridge, not native filesystem fields.
	attributes[5] = attributes[0] & (0x00000002 | ATTR_CMN_OBJTYPE |
		0x00000400 | 0x00000800 | 0x00001000 | 0x00008000 |
		0x00010000 | 0x00020000 | 0x02000000);
	attributes[6] = 0;
	attributes[7] = 0;
	attributes[8] = attributes[3] & (0x00000001 | 0x00000200 | 0x00000400);
	attributes[9] = attributes[4] & 0x00000040;
}

#include <darling/emulation/xnu_syscall/bsd/helper/stat/birthtime.h>

#ifdef __LP64__
#define ATTR_TIMESPEC_SIZE 16
#else
#define ATTR_TIMESPEC_SIZE 8
#endif

static const struct attr_width common_attr_widths[] = {
	{ 0x00000001, 8 }, { 0x00000002, 4 }, { 0x00000004, 8 },
	{ 0x00000008, 4 }, { ATTR_CMN_OBJTAG, 4 }, { 0x00000020, 8 },
	{ 0x00000040, 8 }, { 0x00000080, 8 }, { 0x00000100, 4 },
	{ 0x00000200, ATTR_TIMESPEC_SIZE }, { 0x00000400, ATTR_TIMESPEC_SIZE },
	{ 0x00000800, ATTR_TIMESPEC_SIZE }, { 0x00001000, ATTR_TIMESPEC_SIZE },
	{ 0x00002000, ATTR_TIMESPEC_SIZE }, { ATTR_CMN_FNDRINFO, 32 },
	{ 0x00008000, 4 }, { 0x00010000, 4 }, { 0x00020000, 4 },
	{ 0x00040000, 4 }, { 0x00080000, 4 }, { 0x00100000, 4 },
	{ 0x00200000, 4 }, { 0x00400000, 8 }, { 0x00800000, 16 },
	{ 0x01000000, 16 }, { 0x02000000, 8 }, { 0x04000000, 8 },
	{ 0x08000000, 8 }, { 0x10000000, ATTR_TIMESPEC_SIZE }, { 0x20000000, 4 },
	{ 0x40000000, 4 }, { ATTR_CMN_RETURNED_ATTRS, 20 }, { 0, 0 },
};

static const struct attr_width dir_attr_widths[] = {
	{ 0x00000001, 4 }, { ATTR_DIR_ENTRYCOUNT, 4 }, { 0x00000004, 4 },
	{ 0x00000008, 8 }, { 0x00000010, 4 }, { 0x00000020, 8 }, { 0, 0 },
};

// In packing order, which is the order getattrlist(2) describes them in, not always the order of the bits:
// ATTR_VOL_SPACEUSED (0x00800000) comes right after ATTR_VOL_SPACEAVAIL (getattrlist(2) of macOS 26.7.3, and observed
// there), and ATTR_VOL_FSTYPENAME, ATTR_VOL_FSSUBTYPE and ATTR_VOL_OWNER come after ATTR_VOL_ATTRIBUTES, while
// ATTR_VOL_MOUNTEXTFLAGS, ATTR_VOL_QUOTA_SIZE and ATTR_VOL_RESERVED_SIZE come before it (observed on macOS 26.7.3).
// Tests: darling/tests/getattrlist-volume-sizes.c, darling/tests/getattrlist-volume-order.c
static const struct attr_width volume_attr_widths[] = {
	{ 0x00000001, 4 }, { 0x00000002, 4 }, { 0x00000004, 8 },
	{ 0x00000008, 8 }, { 0x00000010, 8 }, { 0x00800000, 8 }, { 0x00000020, 8 },
	{ 0x00000040, 8 }, { 0x00000080, 4 }, { 0x00000100, 4 },
	{ 0x00000200, 4 }, { 0x00000400, 4 }, { 0x00000800, 4 },
	{ 0x00001000, 8 }, { 0x00002000, 8 }, { 0x00004000, 4 },
	{ 0x00008000, 8 }, { 0x00010000, 8 }, { ATTR_VOL_CAPABILITIES, 32 },
	{ ATTR_VOL_UUID, 16 }, { ATTR_VOL_MOUNTEXTFLAGS, 4 }, { 0x10000000, 8 }, { 0x20000000, 8 },
	{ ATTR_VOL_ATTRIBUTES, 40 }, { ATTR_VOL_FSTYPENAME, 8 }, { ATTR_VOL_FSSUBTYPE, 4 }, { ATTR_VOL_OWNER, 4 },
	{ ATTR_VOL_INFO, 0 }, { 0, 0 },
};

static const struct attr_width file_attr_widths[] = {
	{ 0x00000001, 4 }, { 0x00000002, 8 }, { 0x00000004, 8 },
	{ 0x00000008, 4 }, { 0x00000010, 4 }, { 0x00000020, 4 },
	{ 0x00000200, 8 }, { 0x00000400, 8 }, { ATTR_FILE_RSRCLENGTH, 8 },
	{ 0x00002000, 8 }, { 0, 0 },
};

static const struct attr_width extended_attr_widths[] = {
	{ 0x00000004, 8 }, { 0x00000008, 8 }, { 0x00000010, 8 },
	{ 0x00000020, 8 }, { 0x00000040, 4 }, { 0x00000080, 8 },
	{ 0x00000100, 8 }, { 0x00000200, 8 }, { 0x00000400, 8 }, { 0, 0 },
};

static __SIZE_TYPE__ packed_width(uint32_t mask, const struct attr_width* widths) {
	__SIZE_TYPE__ result = 0;
	for (; widths->bit != 0; ++widths) {
		if (mask & widths->bit)
			result += widths->width;
	}
	return result;
}

extern void *memcpy(void *dest, const void *src, __SIZE_TYPE__ n);
extern void *memset(void *s, int c, __SIZE_TYPE__ n);
extern char *strcpy(char *dest, const char *src);
extern char *strrchr(const char *str, int character);
extern __SIZE_TYPE__ strlen(const char *str);

static int attribute_host_fdpath(int fd, char* output, __SIZE_TYPE__ capacity);

// Attribute fields are four-byte packed, including eight-byte quantities.
static void pack_uint64(char* destination, uint64_t value)
{
	memcpy(destination, &value, sizeof(value));
}

// ATTR_VOL_UUID. Linux gives no persistent volume identity here, so build a
// version 8 (custom) UUID from the device number of the volume root (the caller
// resolves the root, so a path inside the volume gives the same value): distinct
// mounts get distinct values and a mount keeps its value while it is mounted.
static void attribute_volume_uuid(uint64_t device, unsigned char* uuid)
{
	memset(uuid, 0, 16);
	for (int i = 0; i < 6; ++i)
		uuid[i] = (unsigned char)(device >> (8 * i));
	uuid[6] = 0x80 | (unsigned char)((device >> 48) & 0x0f);
	uuid[7] = (unsigned char)(device >> 52);
	uuid[8] = 0x80; // RFC 9562 variant
	memcpy(uuid + 9, "darling", 7);
}

#if !HAS_PATH
static int attribute_fd_finder_info(int fd, int volume, char* output)
{
	if (volume) {
		// The selected volume root is held with O_PATH, which fgetxattr
		// rejects. Follow its proc-fd reference without reopening the directory
		// for read access or resolving a possibly renamed original path.
		char path[64];
		__simple_sprintf(path, "/proc/self/fd/%d", fd);
		return LINUX_SYSCALL(__NR_getxattr, path, XATTR_FINDER_INFO, output, 32);
	}
	return LINUX_SYSCALL(__NR_fgetxattr, fd, XATTR_FINDER_INFO, output, 32);
}
#endif

static void pack_time(char* destination, int64_t seconds, uint64_t nanoseconds)
{
#ifdef __LP64__
	memcpy(destination, &seconds, sizeof(seconds));
	memcpy(destination + sizeof(seconds), &nanoseconds, sizeof(nanoseconds));
#else
	int32_t sec32 = (int32_t)seconds;
	int32_t nsec32 = (int32_t)nanoseconds;
	memcpy(destination, &sec32, sizeof(sec32));
	memcpy(destination + sizeof(sec32), &nsec32, sizeof(nsec32));
#endif
}

static long attribute_fstat(int fd, struct linux_stat* st)
{
#ifdef __NR_fstat64
	// i386: __NR_fstat fills the old, narrower struct stat.
	return LINUX_SYSCALL(__NR_fstat64, fd, st);
#else
	return LINUX_SYSCALL(__NR_fstat, fd, st);
#endif
}

#if HAS_PATH
static int attribute_vchroot_expand(int dfd, const char* path, unsigned long options,
	struct vchroot_expand_args* vc)
{
	__SIZE_TYPE__ len = 0;
	while (len < sizeof(vc->path) && path[len] != '\0')
		++len;
	if (len >= sizeof(vc->path))
		return -ENAMETOOLONG;
	memcpy(vc->path, path, len + 1);
	vc->flags = (options & FSOPT_NOFOLLOW) ? 0 : VCHROOT_FOLLOW;
	vc->dfd = atfd(dfd);
	int rv = vchroot_expand(vc);
	return rv < 0 ? errno_linux_to_bsd(rv) : 0;
}
#endif

// ATTR_CMN_PARENTID: the file ID of the directory that holds the object, found from the object's guest path. The caller
// says whether the object is the root of its volume (a mount point, by ATTR_DIR_MOUNTSTATUS's own test), or -1 when that
// could not be told; the root of the guest is known from its path.
// QUIRK: the root of a volume has no parent directory and answers its own file ID. Not documented. Evidence: black-box
// observation on macOS 26.7.3 and 10.14.4, x86_64 (tier 2): "/" answers 2, its own file ID, on both, and so do the
// roots of other APFS volumes (/private/var/vm on 10.14.4, /System/Volumes/Data on 26.7.3). (An HFS Plus volume root
// answered 1, kHFSRootParentID of TN1150; the guest's volumes are not HFS Plus.)
// Test: darling/tests/getattrlist-common-ids.c (root and mount points)
static int attribute_parent_id(const char* guestPath, int volumeRoot, uint64_t self, uint64_t* parent)
{
	struct vchroot_expand_args vc = { .flags = VCHROOT_FOLLOW, .dfd = -100 };
	struct linux_stat parentStat;
	__SIZE_TYPE__ end = strlen(guestPath);
	long rv;

	while (end > 1 && guestPath[end - 1] == '/')
		--end;
	if (end <= 1 || volumeRoot > 0) {
		*parent = self;
		return 0;
	}
	if (volumeRoot < 0)
		return -EIO;
	while (end > 1 && guestPath[end - 1] != '/')
		--end;
	while (end > 1 && guestPath[end - 1] == '/')
		--end;
	if (end >= sizeof(vc.path))
		return -ENAMETOOLONG;
	memcpy(vc.path, guestPath, end);
	vc.path[end] = '\0';
	rv = vchroot_expand(&vc);
	if (rv < 0)
		return errno_linux_to_bsd(rv);
#ifdef __NR_newfstatat
	rv = LINUX_SYSCALL(__NR_newfstatat, vc.dfd, vc.path, &parentStat, 0);
#else
	rv = LINUX_SYSCALL(__NR_fstatat64, vc.dfd, vc.path, &parentStat, 0);
#endif
	if (rv < 0)
		return errno_linux_to_bsd(rv);
	*parent = parentStat.st_ino;
	// the caller learns this ID too, see ATTR_CMN_IDS below
	darling_id_paths_note(parentStat.st_dev, parentStat.st_ino, vc.path);
	return 0;
}

// ATTR_CMNEXT_RELPATH: the part of a path below its mount point, with its slash, and "/" for the mount point itself
// (observed on macOS 26.7.3 for "/", "/dev" and files below them). NULL if the path is not below the mount point.
static const char* attribute_path_below(const char* path, const char* mountPoint)
{
	__SIZE_TYPE__ length = strlen(mountPoint);

	if (length == 1 && mountPoint[0] == '/')
		return path;
	if (strncmp(path, mountPoint, length) != 0)
		return NULL;
	if (path[length] == '\0')
		return "/";
	return path[length] == '/' ? path + length : NULL;
}

// Packs a string of the given size, with its NUL, as an attrreference_t and the text in the variable part.
static void attribute_pack_string(char* next, char** variable, const char* text, __SIZE_TYPE__ size)
{
	((int32_t*)next)[0] = *variable - next;
	((uint32_t*)next)[1] = size;
	memcpy(*variable, text, size);
	*variable += (size + 3) & ~((__SIZE_TYPE__)3);
}

// What the volume attributes of an object are made of.
struct volume_attrs {
	const char* name;               // ATTR_VOL_NAME, with the length including the NUL
	__SIZE_TYPE__ nameLength;
	const struct bsd_statfs64* fs;  // the attributes taken from statfs (VOLUME_STATFS_ATTRS, and the capabilities of the file system)
	uint64_t device;                // for ATTR_VOL_UUID
	uint32_t fileCount;             // ATTR_VOL_FILECOUNT and ATTR_VOL_DIRCOUNT
	uint32_t folderCount;
};

static __SIZE_TYPE__ volume_string_size(__SIZE_TYPE__ length)
{
	return (length + 3) & ~((__SIZE_TYPE__)3);
}

// The room the text of the string attributes among `packed` takes in the variable part.
static __SIZE_TYPE__ volume_strings_size(uint32_t packed, const struct volume_attrs* volume)
{
	__SIZE_TYPE__ size = 0;
	if (packed & ATTR_VOL_NAME)
		size += volume_string_size(volume->nameLength);
	if (packed & ATTR_VOL_MOUNTPOINT)
		size += volume_string_size(strlen(volume->fs->f_mntonname) + 1);
	if (packed & ATTR_VOL_MOUNTEDDEVICE)
		size += volume_string_size(strlen(volume->fs->f_mntfromname) + 1);
	if (packed & ATTR_VOL_FSTYPENAME)
		size += volume_string_size(strlen(volume->fs->f_fstypename) + 1);
	return size;
}

static void volume_pack_string(char* next, char** variable, const char* text)
{
	__SIZE_TYPE__ length = strlen(text) + 1;
	((int32_t*)next)[0] = *variable - next;
	((uint32_t*)next)[1] = length;
	memcpy(*variable, text, length);
	*variable += volume_string_size(length);
}

// Packs the volume attributes in `packed` in the order of volume_attr_widths, from `next`, with the text of the strings from
// `variable`. The buffer is zeroed: an attribute that has no value (PACK_INVAL slots, references too) stays zero.
// Returns the end of the fixed part.
static char* volume_pack(uint32_t packed, const struct volume_attrs* volume, char* next, char** variable)
{
	for (const struct attr_width* width = volume_attr_widths; width->bit; ++width) {
		if (!(packed & width->bit))
			continue;
		switch (width->bit) {
			case ATTR_VOL_FSTYPE:
				*((uint32_t*)next) = (uint32_t)volume->fs->f_type;
				break;
			case ATTR_VOL_SIZE:
				pack_uint64(next, (uint64_t)volume->fs->f_blocks * volume->fs->f_bsize);
				break;
			case ATTR_VOL_SPACEFREE:
				pack_uint64(next, (uint64_t)volume->fs->f_bfree * volume->fs->f_bsize);
				break;
			case ATTR_VOL_SPACEAVAIL:
				pack_uint64(next, (uint64_t)volume->fs->f_bavail * volume->fs->f_bsize);
				break;
			case ATTR_VOL_MINALLOCATION:
				pack_uint64(next, volume->fs->f_bsize);
				break;
			case ATTR_VOL_IOBLOCKSIZE:
				*((uint32_t*)next) = (uint32_t)volume->fs->f_iosize;
				break;
			case ATTR_VOL_SPACEUSED:
				pack_uint64(next, (uint64_t)(volume->fs->f_blocks - volume->fs->f_bfree) * volume->fs->f_bsize);
				break;
			case ATTR_VOL_FILECOUNT:
				*((uint32_t*)next) = volume->fileCount;
				break;
			case ATTR_VOL_DIRCOUNT:
				*((uint32_t*)next) = volume->folderCount;
				break;
			case ATTR_VOL_MOUNTPOINT:
				volume_pack_string(next, variable, volume->fs->f_mntonname);
				break;
			case ATTR_VOL_NAME:
				volume_pack_string(next, variable, volume->name);
				break;
			case ATTR_VOL_MOUNTFLAGS:
				*((uint32_t*)next) = volume->fs->f_flags;
				break;
			case ATTR_VOL_MOUNTEDDEVICE:
				volume_pack_string(next, variable, volume->fs->f_mntfromname);
				break;
			case ATTR_VOL_CAPABILITIES:
				volume_capabilities((uint32_t*)next, volume->fs->f_fstypename);
				break;
			case ATTR_VOL_UUID:
				attribute_volume_uuid(volume->device, (unsigned char*)next);
				break;
			case ATTR_VOL_MOUNTEXTFLAGS:
				// no extended mount flags are kept (struct statfs has none either)
				break;
			case ATTR_VOL_FSTYPENAME:
				volume_pack_string(next, variable, volume->fs->f_fstypename);
				break;
			case ATTR_VOL_FSSUBTYPE:
				*((uint32_t*)next) = volume->fs->f_fssubtype;
				break;
			case ATTR_VOL_OWNER:
				*((uint32_t*)next) = volume->fs->f_owner;
				break;
			case ATTR_VOL_ATTRIBUTES:
				attribute_pack_support((uint32_t*)next);
				break;
		}
		next += width->width;
	}
	return next;
}

// appledouble.h
int appledouble_entry_hidden(int dirfd, const char* name);

static int count_directory_entries(int fd, const char* path, uint32_t* count) {
	int rv = 0;
	char buf[1024];
	int tmp_fd;

	*count = 0;

	// A duplicate shares the caller's offset; open an independent description.
	tmp_fd = LINUX_SYSCALL(__NR_openat, fd, path, LINUX_O_RDONLY | LINUX_O_DIRECTORY, 0);
	if (tmp_fd < 0)
		return errno_linux_to_bsd(tmp_fd);

	while (1) {
		rv = LINUX_SYSCALL(__NR_getdents64, tmp_fd, buf, sizeof(buf));
		if (rv < 0) {
			rv = errno_linux_to_bsd(rv);
			goto attr_dir_entrycount_out;
		} else if (rv == 0) {
			break;
		}

		for (char* iter = buf; iter < buf + rv; iter += ((struct linux_dirent64*)iter)->d_reclen) {
			struct linux_dirent64* entry = (struct linux_dirent64*)iter;
			if (entry->d_name[0] == '.' && (entry->d_name[1] == '\0' ||
				(entry->d_name[1] == '.' && entry->d_name[2] == '\0')))
				continue;
			if (appledouble_entry_hidden(tmp_fd, entry->d_name))
				continue;
			if (*count == UINT32_MAX) {
				rv = -EOVERFLOW;
				goto attr_dir_entrycount_out;
			}
			++*count;
		}
	}

attr_dir_entrycount_out:
	close_internal(tmp_fd);
	return rv < 0 ? rv : 0;
}

#if HAS_PATH
// The last component of a caller's path, or NULL when the path ends in "/", ".", ".." or has no component (it then names
// the directory it was resolved from, never an entry of its own).
static const char* attribute_last_component(const char* path, __SIZE_TYPE__* length)
{
	__SIZE_TYPE__ end = strlen(path);
	while (end > 0 && path[end - 1] == '/') --end;
	__SIZE_TYPE__ start = end;
	while (start > 0 && path[start - 1] != '/') --start;
	__SIZE_TYPE__ n = end - start;
	if (n == 0 || (n == 1 && path[start] == '.') || (n == 2 && path[start] == '.' && path[start + 1] == '.'))
		return NULL;
	*length = n;
	return path + start;
}
#endif

static uint32_t linux_mode_to_vtype(unsigned int mode)
{
	if (S_ISREG(mode)) return 1; // VREG
	if (S_ISDIR(mode)) return 2; // VDIR
	if (S_ISBLK(mode)) return 3; // VBLK
	if (S_ISCHR(mode)) return 4; // VCHR
	if (S_ISLNK(mode)) return 5; // VLNK
	if (S_ISSOCK(mode)) return 6; // VSOCK
	if (S_ISFIFO(mode)) return 7; // VFIFO
	return 0; // VNON
}

static int attribute_validate_request_for_kind(struct xnu_attrlist* alist, unsigned long options, int is_dir)
{
	if (alist->bitmapcount != ATTR_BIT_MAP_COUNT)
		return -EINVAL;
	if (alist->volattr & ~ATTR_VOL_VALIDMASK)
		return -EINVAL;
	if (alist->volattr) {
		// Darwin's volume-common table is narrower than the object table.
		if (alist->commonattr & ~0xa7e7ffffU)
			return -EINVAL;
		if ((alist->commonattr & 0x07c00000U) &&
			!(alist->commonattr & ATTR_CMN_RETURNED_ATTRS))
			return -EINVAL;
	}
	// Darwin routes volume requests separately from per-object groups.
	// Common-extended attributes may accompany them, but legacy forks may not.
	if (alist->volattr && (alist->fileattr || alist->dirattr ||
		(alist->forkattr && !(options & FSOPT_ATTR_CMN_EXTENDED))))
		return -EINVAL;
	if ((is_dir != 0 && (alist->dirattr & ~0x3fU)) ||
		(is_dir != 1 && (alist->fileattr & ~0x37ffU)) ||
		(alist->forkattr & ~0x7ffU))
		return -EINVAL;
	if (options & FSOPT_ATTR_CMN_EXTENDED) {
		if (alist->forkattr & 3U)
			return -EINVAL;
	} else if ((alist->forkattr & 0x7fcU) || (alist->commonattr & 0x00180000U)) {
		return -EINVAL;
	}

	int returnSupportedAttributes = (alist->commonattr & ATTR_CMN_RETURNED_ATTRS) != 0;
	int packInvalidAttributes = (options & FSOPT_PACK_INVAL_ATTRS) != 0;
	if (packInvalidAttributes && !returnSupportedAttributes)
		return -EINVAL;

	uint32_t forkSupported = (options & FSOPT_ATTR_CMN_EXTENDED) ? EXTENDED_SUPPORTED : FORK_SUPPORTED;
	if (!returnSupportedAttributes && (alist->commonattr & (COMMON_SUPPORTED | COMMON_NO_VALUE)) != alist->commonattr)
		return -ENOTSUP;
	if (!returnSupportedAttributes && (alist->volattr & VOLUME_SUPPORTED) != alist->volattr)
		return -ENOTSUP;
	if (!returnSupportedAttributes && is_dir != 0 && (alist->dirattr & DIR_SUPPORTED_ALL) != alist->dirattr)
		return -ENOTSUP;
	if (!returnSupportedAttributes && is_dir != 1 && (alist->fileattr & FILE_SUPPORTED_ALL) != alist->fileattr)
		return -ENOTSUP;
	if (!returnSupportedAttributes && !alist->volattr && (alist->forkattr & forkSupported) != alist->forkattr)
		return -ENOTSUP;

	return 0;
}

#if HAS_PATH
static int attribute_validate_request(struct xnu_attrlist* alist, unsigned long options)
{
	return attribute_validate_request_for_kind(alist, options, -1);
}
#endif

static int attribute_directory_mount_status(int fd, const char* path, uint32_t* status);

static int attribute_is_zero(const char* bytes, __SIZE_TYPE__ length)
{
	for (__SIZE_TYPE__ i = 0; i < length; ++i)
		if (bytes[i])
			return 0;
	return 1;
}

static long
attribute_get_object(int fd,

#if HAS_PATH
const char* path,
#endif

struct xnu_attrlist* alist, void *attributeBuffer, __SIZE_TYPE__ bufferSize, unsigned long options,
int bulk)
{
	int rv;
	char *ourBuffer, *next;
	__SIZE_TYPE__ spaceNeeded = 4; // 4 bytes for the length header
	int returnSupportedAttributes;
	int packInvalidAttributes;
	struct linux_stat fileStat;
	char* itemName = NULL;
	__SIZE_TYPE__ itemNameLength = 0;
	__SIZE_TYPE__ fullPathLength = 0;
	char fullPath[4096];
	__SIZE_TYPE__ variableSize = 0;
	__SIZE_TYPE__ fixedSize;
	uint32_t packedCommon;
	uint32_t packedDir;
	uint32_t packedFile;
	uint32_t packedExtended;
	uint32_t packedVolume;
	uint32_t directoryCount = 0;
	uint32_t mountStatus = 0;
	uint32_t availableDir = DIR_SUPPORTED_ALL;
	uint32_t availableCommon = COMMON_SUPPORTED;
	uint32_t availableExtended = EXTENDED_SUPPORTED;
	// ATTR_CMNEXT_RELPATH: the end of fullPath, or "/"
	const char* relativePath = "/";
	__SIZE_TYPE__ relativePathLength = 0;
	__SIZE_TYPE__ canonicalPathLength = 0;
	struct darling_birthtime birthStat = {0};
	uint32_t userAccess = 0;
	uint32_t bsdFlags = 0;
	uint64_t parentId = 0;
	int fullPathValid = 0;
	char volumeName[1024];
	struct bsd_statfs64 volumeFs;
	struct volume_attrs volume = { .name = volumeName, .fs = &volumeFs };

	if (!alist)
		return -EFAULT;

#if HAS_PATH
	if (!path)
		return -EFAULT;

	struct vchroot_expand_args vc;
	rv = attribute_vchroot_expand(fd, path, options, &vc);
	if (rv == -ENOTDIR)
	{
		long fork = rsrc_fork_refused(atfd(fd), path);
		if (fork != RSRC_NOT_FORK)
			return fork;
	}
	if (rv < 0)
		return rv;

#ifdef __NR_newfstatat
	rv = LINUX_SYSCALL(__NR_newfstatat, vc.dfd, vc.path, &fileStat,
		(options & FSOPT_NOFOLLOW) ? LINUX_AT_SYMLINK_NOFOLLOW : 0);
#else
	rv = LINUX_SYSCALL(__NR_fstatat64, vc.dfd, vc.path, &fileStat,
		(options & FSOPT_NOFOLLOW) ? LINUX_AT_SYMLINK_NOFOLLOW : 0);
#endif
	if (rv == -LINUX_ENOTDIR)
	{
		long fork = rsrc_fork_refused(atfd(fd), path);
		if (fork != RSRC_NOT_FORK)
			return fork;
	}
	if (rv < 0)
		return errno_linux_to_bsd(rv);
	// A symbolic link stored as an XSym file (FAT, exFAT) is a regular file to Linux: report it as a link, as lstat() does
	// Turns the stat into a link's; Example (#bybylang): if nofollow { xsym_fixup(path, st) }
	if (options & FSOPT_NOFOLLOW)
		xsym_stat_fixup(vc.dfd, vc.path, &fileStat);
#else
	rv = attribute_fstat(fd, &fileStat);
	if (rv < 0)
		return errno_linux_to_bsd(rv);
#endif

	if (!bulk) {
		rv = attribute_validate_request_for_kind(alist, options, S_ISDIR(fileStat.st_mode));
		if (rv < 0)
			return rv;
	}

	// the caller learns the object's IDs: remember where it is, for fsgetpath()
	if ((alist->commonattr & ATTR_CMN_IDS) ||
		((options & FSOPT_ATTR_CMN_EXTENDED) && (alist->forkattr & ATTR_CMNEXT_LINKID))) {
#if HAS_PATH
		darling_id_paths_note(fileStat.st_dev, fileStat.st_ino, vc.path);
#else
		char hostPath[DARLING_ID_PATH_MAX];
		if (attribute_host_fdpath(fd, hostPath, sizeof(hostPath)) >= 0)
			darling_id_paths_note(fileStat.st_dev, fileStat.st_ino, hostPath);
#endif
	}

	returnSupportedAttributes = (alist->commonattr & ATTR_CMN_RETURNED_ATTRS) != 0;
	packInvalidAttributes = (options & FSOPT_PACK_INVAL_ATTRS) != 0;
	if (alist->volattr)
		availableCommon &= ~(0x07c00000U | ATTR_CMN_OBJTYPE);

	if ((alist->dirattr & ATTR_DIR_ENTRYCOUNT) && S_ISDIR(fileStat.st_mode)) {
#if HAS_PATH
		rv = count_directory_entries(vc.dfd, vc.path, &directoryCount);
#else
		rv = count_directory_entries(fd, ".", &directoryCount);
#endif
		if (rv < 0)
			return rv;
	}

	// the mount status also tells ATTR_CMN_PARENTID that a directory is the root of its volume
	int parentNeeded = (alist->commonattr & availableCommon & (ATTR_CMN_PARENTID | ATTR_CMN_PAROBJID)) != 0;
	uint32_t extendedPaths = (alist->volattr || !(options & FSOPT_ATTR_CMN_EXTENDED)) ? 0 :
		(alist->forkattr & ATTR_CMNEXT_PATHS);
	int directoryRootKnown = 1;
	if (((alist->dirattr & 4) || parentNeeded) && S_ISDIR(fileStat.st_mode)) {
#if HAS_PATH
		rv = attribute_directory_mount_status(vc.dfd, vc.path, &mountStatus);
#else
		rv = attribute_directory_mount_status(fd, NULL, &mountStatus);
#endif
		if (rv < 0) {
			availableDir &= ~4U;
			directoryRootKnown = 0;
		}
	}

	int needGuestPath = (alist->commonattr & 0x08000000) || parentNeeded || extendedPaths ||
		(!bulk && (alist->commonattr & ATTR_CMN_NAME));
#if HAS_PATH
	int haveGuestPath = 0;
#endif
	if (needGuestPath) {
#if HAS_PATH
		// O_PATH resolves the object without requiring read access or opening
		// devices/FIFOs for I/O. Convert its kernel path into the guest namespace.
		int pathfd = LINUX_SYSCALL(__NR_openat, vc.dfd, vc.path,
			010000000 | LINUX_O_CLOEXEC | ((options & FSOPT_NOFOLLOW) ? LINUX_O_NOFOLLOW : 0), 0);
#else
		int pathfd = fd; // Borrow the caller's descriptor; never close it.
#endif
		rv = pathfd < 0 ? errno_linux_to_bsd(pathfd) : 0;
		if (rv == 0) {
			struct vchroot_fdpath_args args = { .fd = pathfd, .path = fullPath, .maxlen = sizeof(fullPath) };
			rv = vchroot_fdpath(&args);
			if (rv < 0)
				rv = errno_linux_to_bsd(rv);
			else if (extendedPaths & ATTR_CMNEXT_RELPATH) {
				char hostPath[4096];
				struct bsd_statfs64 mount;
				long found = attribute_host_fdpath(pathfd, hostPath, sizeof(hostPath));
				if (found >= 0)
					found = guest_mount_statfs(hostPath, &mount);
				if (found >= 0)
					relativePath = attribute_path_below(fullPath, mount.f_mntonname);
				if (found < 0 || !relativePath)
					availableExtended &= ~ATTR_CMNEXT_RELPATH;
				else
					relativePathLength = strlen(relativePath) + 1;
			}
#if HAS_PATH
			close_internal(pathfd);
#endif
		}
		if (rv < 0) {
#if !HAS_PATH
			if (alist->commonattr & ATTR_CMN_NAME)
				return rv;
#endif
			availableCommon &= ~(alist->commonattr & (0x08000000 | ATTR_CMN_PARENTID | ATTR_CMN_PAROBJID));
			availableExtended &= ~ATTR_CMNEXT_PATHS;
		} else {
			fullPathValid = 1;
#if HAS_PATH
			haveGuestPath = 1;
#endif
			if (alist->commonattr & 0x08000000)
				fullPathLength = strlen(fullPath) + 1;
			// there are no firmlinks here, so the path without them is the path
			if (extendedPaths & ATTR_CMNEXT_NOFIRMLINKPATH)
				canonicalPathLength = strlen(fullPath) + 1;
		}
	}

	if (parentNeeded) {
		rv = fullPathValid ? attribute_parent_id(fullPath,
			S_ISDIR(fileStat.st_mode) ? (directoryRootKnown ? (int)mountStatus : -1) : 0, fileStat.st_ino, &parentId) : -1;
		if (rv < 0)
			availableCommon &= ~(ATTR_CMN_PARENTID | ATTR_CMN_PAROBJID);
	}

	// ATTR_CMN_DATA_PROTECT_FLAGS: a file or directory has the class macOS gives one whose class was never set;
	// any other kind of object has none.
	if (darling_protection_class_of_mode(fileStat.st_mode) < 0)
		availableCommon &= ~ATTR_CMN_DATA_PROTECT_FLAGS;

	if (alist->commonattr & ATTR_CMN_NAME) {
#if HAS_PATH
		const char* namePath = (!bulk && haveGuestPath) ? fullPath : (bulk ? path : vc.path);
#else
		const char* namePath = fullPath;
#endif
		__SIZE_TYPE__ end = strlen(namePath);
		while (end > 1 && namePath[end - 1] == '/') --end;
		itemName = (char*)namePath;
		for (__SIZE_TYPE__ i = 0; i < end; ++i)
			if (namePath[i] == '/' && i + 1 < end) itemName = (char*)namePath + i + 1;
		itemNameLength = namePath + end - itemName + 1;
#if HAS_PATH
		// The prefix directory spelled through the host (/Volumes/SystemRoot/<prefix>) is the guest's "/", and the guest
		// path then names it "/". The directory has an entry name of its own, which Libc's realpath() copies back into
		// the path it is walking: with "/" the walk moves to the parent and loses everything below the prefix.
		// The caller's last component is that name, unless it is a symbolic link that was followed: the link is named
		// by its target, "/". vc was expanded with the caller's follow option, so the link is looked for in a second
		// expansion that never follows (a link written with a trailing slash is still taken for its target there).
		// The name is the caller's spelling; the on-disk case is not restored.
		if (!bulk && haveGuestPath && end == 1 && namePath[0] == '/')
		{
			__SIZE_TYPE__ entryLength;
			const char* entry = attribute_last_component(path, &entryLength);
			struct vchroot_expand_args entryVc;
			struct linux_stat entryStat;
			if (entry && attribute_vchroot_expand(fd, path, options | FSOPT_NOFOLLOW, &entryVc) == 0)
			{
#ifdef __NR_newfstatat
				int lrv = LINUX_SYSCALL(__NR_newfstatat, entryVc.dfd, entryVc.path, &entryStat, LINUX_AT_SYMLINK_NOFOLLOW);
#else
				int lrv = LINUX_SYSCALL(__NR_fstatat64, entryVc.dfd, entryVc.path, &entryStat, LINUX_AT_SYMLINK_NOFOLLOW);
#endif
				if (lrv == 0 && !S_ISLNK(entryStat.st_mode))
				{
					itemName = (char*)entry;
					itemNameLength = entryLength + 1;
				}
			}
		}
#endif
	}

	if (alist->commonattr & 0x00000200) {
		// Creation time is not ctime. If statx or the backing filesystem cannot
		// supply it, omit the returned bit (and retain only an invalid slot).
#if HAS_PATH
		if (!darling_birthtime_at(vc.dfd, vc.path,
				(options & FSOPT_NOFOLLOW) ? LINUX_AT_SYMLINK_NOFOLLOW : 0, &birthStat))
#else
		if (!darling_birthtime_at(fd, "", 0x1000 /* AT_EMPTY_PATH */, &birthStat))
#endif
			availableCommon &= ~0x00000200U;
	}

	// ATTR_CMN_FLAGS: the chflags flags kept in an extended attribute (a symlink has none)
	if ((alist->commonattr & 0x00040000) && darling_bsdflags_applies(fileStat.st_mode)) {
#if HAS_PATH
		bsdFlags = darling_bsdflags_get_at(vc.dfd, vc.path, (options & FSOPT_NOFOLLOW) ? 1 : 0);
#else
		bsdFlags = darling_bsdflags_get_fd(fd);
#endif
	}

	if (alist->commonattr & 0x00200000) {
		// faccessat's original Linux ABI has no flags argument and cannot
		// test effective credentials. faccessat2 is syscall 439 on our
		// supported Linux ARM64, x86_64 and i386 ABIs.
		for (unsigned mode = 1; mode <= 4; mode <<= 1) {
#if HAS_PATH
			rv = LINUX_SYSCALL(439, vc.dfd, vc.path, mode,
				0x200 | ((options & FSOPT_NOFOLLOW) ? LINUX_AT_SYMLINK_NOFOLLOW : 0)); // AT_EACCESS
#else
			rv = LINUX_SYSCALL(439, fd, "", mode, 0x200 | 0x1000); // AT_EACCESS | AT_EMPTY_PATH
#endif
			if (rv == 0)
				userAccess |= mode;
			else if (rv != -EACCES && rv != -EPERM && rv != -EROFS) {
				// Unknown availability is not equivalent to denied access.
				availableCommon &= ~0x00200000U;
				userAccess = 0;
				break;
			}
		}
	}

	// The volume attributes describe the volume that holds the object (the caller passes the volume root, but any
	// object names its volume). Its mount is found by the host path of the object, as statfs does.
	uint32_t unavailableVolume = VOLUME_COUNT_ATTRS;
	if (alist->volattr && ((alist->volattr & (ATTR_VOL_NAME | VOLUME_STATFS_ATTRS | ATTR_VOL_CAPABILITIES | VOLUME_COUNT_ATTRS))
			|| (alist->commonattr & 0x00000200))) {
		char hostPath[4096];
#if HAS_PATH
		int pathfd = LINUX_SYSCALL(__NR_openat, vc.dfd, vc.path,
			010000000 | LINUX_O_CLOEXEC | ((options & FSOPT_NOFOLLOW) ? LINUX_O_NOFOLLOW : 0), 0);
#else
		int pathfd = fd; // Borrow the caller's descriptor; never close it.
#endif
		rv = pathfd < 0 ? errno_linux_to_bsd(pathfd) : attribute_host_fdpath(pathfd, hostPath, sizeof(hostPath));
#if HAS_PATH
		if (pathfd >= 0)
			close_internal(pathfd);
#endif
		if (rv >= 0 && (alist->volattr & ATTR_VOL_NAME))
			rv = guest_mount_volume_name(hostPath, volumeName, sizeof(volumeName));
		if (rv >= 0 && (alist->volattr & ATTR_VOL_NAME))
			volume.nameLength = strlen(volumeName) + 1;
		if (rv >= 0 && (alist->volattr & (VOLUME_STATFS_ATTRS | ATTR_VOL_CAPABILITIES)))
			rv = guest_mount_statfs(hostPath, &volumeFs);
		struct guest_volume_info info;
		int isVolumeRoot = 0;
		if (rv >= 0 && guest_mount_volume_info(hostPath, &info, &isVolumeRoot)) {
			unavailableVolume = 0;
			volume.fileCount = info.file_count;
			volume.folderCount = info.folder_count;
			// Linux has no creation time for a FUSE file system: that of its root is the volume's
			if ((alist->commonattr & 0x00000200) && !(availableCommon & 0x00000200U) && isVolumeRoot) {
				birthStat.seconds = info.create_time;
				birthStat.nanoseconds = 0;
				availableCommon |= 0x00000200U;
			}
		}
		if (rv < 0)
			return rv;
	}

	if (!returnSupportedAttributes && (alist->volattr & unavailableVolume))
		return -ENOTSUP;

	int reserveAllRequested = packInvalidAttributes || !returnSupportedAttributes;
	packedCommon = reserveAllRequested ? alist->commonattr :
		(alist->commonattr & (availableCommon | ATTR_CMN_RETURNED_ATTRS));
	packedDir = reserveAllRequested ? alist->dirattr : (alist->dirattr & availableDir);
	packedFile = reserveAllRequested ? alist->fileattr : (alist->fileattr & FILE_SUPPORTED_ALL);
	// File and directory groups are mutually exclusive for a concrete object,
	// including when unsupported attributes within that group are packed.
	if (S_ISDIR(fileStat.st_mode))
		packedFile = 0;
	else
		packedDir = 0;
	packedExtended = alist->volattr ? 0 :
		(reserveAllRequested ? alist->forkattr : (alist->forkattr & availableExtended));
	packedVolume = reserveAllRequested ? alist->volattr : (alist->volattr & VOLUME_SUPPORTED & ~unavailableVolume);
	volume.device = fileStat.st_dev;

	// The fixed-size part has room for every requested attribute of the
	// object's kind, also for one that is not returned; returned ones
	// are packed from the start and the unused room stays at the end.
	// (The attribute group that does not apply to the object, file or
	// directory, gets no room.)
	uint32_t reservedCommon = alist->volattr ? packedCommon : alist->commonattr;
	uint32_t reservedDir = S_ISDIR(fileStat.st_mode) ? alist->dirattr : 0;
	uint32_t reservedFile = S_ISDIR(fileStat.st_mode) ? 0 : alist->fileattr;
	uint32_t reservedFork = alist->volattr ? 0 : alist->forkattr;
	spaceNeeded += packed_width(reservedCommon, common_attr_widths);
	spaceNeeded += packed_width(reservedDir, dir_attr_widths);
	spaceNeeded += packed_width(reservedFile, file_attr_widths);
	spaceNeeded += packed_width(reservedFork, extended_attr_widths);
	if (packedCommon & 0x00000001)
		variableSize += (itemNameLength + 3) & ~((__SIZE_TYPE__)3);
	if (packedCommon & 0x08000000)
		variableSize += (fullPathLength + 3) & ~((__SIZE_TYPE__)3);
	if (packedExtended & ATTR_CMNEXT_RELPATH)
		variableSize += (relativePathLength + 3) & ~((__SIZE_TYPE__)3);
	if (packedExtended & ATTR_CMNEXT_NOFIRMLINKPATH)
		variableSize += (canonicalPathLength + 3) & ~((__SIZE_TYPE__)3);
	variableSize += volume_strings_size(packedVolume, &volume);
	spaceNeeded += variableSize;
	spaceNeeded += packed_width(packedVolume, volume_attr_widths);

	// Only a buffer too small for the length field is an error. A larger
	// buffer that cannot hold everything gets the leading part of the
	// result, and the length field always holds the full size, with or
	// without FSOPT_REPORT_FULLSIZE (as observed on macOS).
	if (!attributeBuffer || bufferSize < 4)
		return -ERANGE;
	fixedSize = spaceNeeded - variableSize;
	ourBuffer = (char*) __builtin_alloca(spaceNeeded);
	memset(ourBuffer, 0, spaceNeeded);
	next = ourBuffer + 4;
	char* variable = ourBuffer + fixedSize;
	uint32_t* returned = NULL;
	if (returnSupportedAttributes) {
		returned = (uint32_t*)next;
		returned[0] = (alist->commonattr & availableCommon) | ATTR_CMN_RETURNED_ATTRS;
		// ATTR_VOL_INFO only says that volume attributes are asked for: macOS 26.7.3 does not return it
		returned[1] = alist->volattr & VOLUME_SUPPORTED & ~ATTR_VOL_INFO & ~unavailableVolume;
		returned[2] = packedDir & availableDir;
		returned[3] = packedFile & FILE_SUPPORTED_ALL;
		returned[4] = alist->volattr ? 0 : (alist->forkattr & availableExtended);
		next += sizeof(uint32_t) * ATTR_BIT_MAP_COUNT;
	}
	// ERROR is ordered immediately after RETURNED_ATTRS, not by bit value.
	// Successful ordinary records may omit it; PACK_INVAL reserves it.
	if (packedCommon & ATTR_CMN_ERROR) {
		uint32_t error = 0;
		memcpy(next, &error, sizeof(error));
		next += sizeof(error);
		if (returned)
			returned[0] |= ATTR_CMN_ERROR;
	}
	for (const struct attr_width* width = common_attr_widths; width->bit != 0; ++width) {
		if (!(packedCommon & width->bit))
			continue;
		if (width->bit == ATTR_CMN_RETURNED_ATTRS || width->bit == ATTR_CMN_ERROR) {
			continue;
		} else if (width->bit == 0x00000001) {
			int32_t* reference = (int32_t*)next;
			reference[0] = variable - next;
			((uint32_t*)next)[1] = itemNameLength;
			if (itemNameLength) memcpy(variable, itemName, itemNameLength - 1);
			variable += (itemNameLength + 3) & ~((__SIZE_TYPE__)3);
		} else if (width->bit == 0x00000002) {
			*((uint32_t*)next) = (uint32_t)fileStat.st_dev;
		} else if (width->bit == 0x00000004) {
			unsigned long long fsid = guest_mount_fsid(fileStat.st_dev);
			((uint32_t*)next)[0] = (uint32_t)fsid;
			((uint32_t*)next)[1] = (uint32_t)(fsid >> 32);
		} else if (width->bit == 0x00000008) {
			if (!alist->volattr)
				*((uint32_t*)next) = linux_mode_to_vtype(fileStat.st_mode);
		} else if (width->bit == ATTR_CMN_OBJID || width->bit == ATTR_CMN_OBJPERMANENTID) {
			// A volume with 64-bit object IDs (VOL_CAP_FMT_64BIT_OBJECT_IDS, as ours) leaves the 32-bit
			// fid_objno undefined: it is the low half of the file ID, with no generation.
			((uint32_t*)next)[0] = (uint32_t)fileStat.st_ino;
			((uint32_t*)next)[1] = 0;
		} else if (width->bit == ATTR_CMN_PAROBJID) {
			// in the form of ATTR_CMN_OBJID
			if (availableCommon & ATTR_CMN_PAROBJID)
				((uint32_t*)next)[0] = (uint32_t)parentId;
		} else if (width->bit == ATTR_CMN_SCRIPT) {
			*((uint32_t*)next) = TEXT_ENCODING_MAC_UNICODE;
		} else if (width->bit == ATTR_CMN_EXTENDED_SECURITY) {
			// QUIRK: an object without an access control list (none are stored here) has an empty value, and with
			// ATTR_CMN_RETURNED_ATTRS the attribute is left out like an empty ATTR_CMN_FNDRINFO.
			// Not documented. Evidence: observed on macOS 26.7.3 and 27.3 (tier 2).
			// Test: darling/tests/getattrlist-extended-attributes.c
			if (returnSupportedAttributes && !packInvalidAttributes && !bulk) {
				returned[0] &= ~ATTR_CMN_EXTENDED_SECURITY;
				continue;
			}
			if (availableCommon & ATTR_CMN_EXTENDED_SECURITY)
				((int32_t*)next)[0] = variable - next;
		} else if (width->bit == ATTR_CMN_UUID || width->bit == ATTR_CMN_GRPUUID) {
			// QUIRK: zero for an object whose owner or group was never set as a UUID, also when it has an owner ID.
			// Not documented. Evidence: observed on macOS 26.7.3 and 27.3, APFS (tier 2).
			// Test: darling/tests/getattrlist-extended-attributes.c
		} else if (width->bit == ATTR_CMN_OBJTAG) {
			*((uint32_t*)next) = VT_HFS;
		} else if (width->bit == 0x00000200) {
			if (availableCommon & 0x00000200)
				pack_time(next, birthStat.seconds, birthStat.nanoseconds);
		} else if (width->bit == 0x00000800) {
			pack_time(next, fileStat.st_ctime, fileStat.st_ctime_nsec);
		} else if (width->bit == 0x00000400) {
			pack_time(next, fileStat.st_mtime, fileStat.st_mtime_nsec);
		} else if (width->bit == 0x00001000) {
			pack_time(next, fileStat.st_atime, fileStat.st_atime_nsec);
		} else if (width->bit == ATTR_CMN_FNDRINFO) {
#if HAS_PATH
			rv = (options & FSOPT_NOFOLLOW) ?
				LINUX_SYSCALL(__NR_lgetxattr, vc.path, XATTR_FINDER_INFO, next, 32) :
				LINUX_SYSCALL(__NR_getxattr, vc.path, XATTR_FINDER_INFO, next, 32);
#else
			rv = attribute_fd_finder_info(fd, alist->volattr != 0, next);
#endif
			if (rv < 0)
				memset(next, 0, 32);
			// getattrlist() with ATTR_CMN_RETURNED_ATTRS leaves an all-zero
			// (or missing) FinderInfo out of the returned attributes and packs
			// the attributes after it in its place; its 32 bytes stay reserved,
			// unused, at the end of the fixed-size part. getattrlistbulk(),
			// FSOPT_PACK_INVAL_ATTRS, and calls without ATTR_CMN_RETURNED_ATTRS
			// always pack the 32 bytes in place.
			if (returnSupportedAttributes && !bulk && !packInvalidAttributes && attribute_is_zero(next, 32)) {
				memset(next, 0, 32);
				returned[0] &= ~ATTR_CMN_FNDRINFO;
				continue;
			}
		} else if (width->bit == 0x00008000) {
			*((uint32_t*)next) = stat_uid_linux_to_bsd(fileStat.st_uid);
		} else if (width->bit == 0x00010000) {
			*((uint32_t*)next) = stat_gid_linux_to_bsd(fileStat.st_gid);
		} else if (width->bit == 0x00020000) {
			*((uint32_t*)next) = fileStat.st_mode;
		} else if (width->bit == 0x00040000) {
			*((uint32_t*)next) = bsdFlags;
		} else if (width->bit == 0x00080000 || width->bit == 0x00100000) {
			// Generation/document IDs need persistent tracking that the
			// bridge does not provide. Zero is an invalid placeholder,
			// not a valid identifier to advertise in RETURNED_ATTRS.
			*((uint32_t*)next) = 0;
		} else if (width->bit == 0x00200000) {
			*((uint32_t*)next) = userAccess;
		} else if (width->bit == 0x02000000) {
			if (availableCommon & 0x02000000)
				pack_uint64(next, fileStat.st_ino);
		} else if (width->bit == ATTR_CMN_PARENTID) {
			if (availableCommon & ATTR_CMN_PARENTID)
				pack_uint64(next, parentId);
		} else if (width->bit == 0x08000000) {
			if (fullPathLength) {
				int32_t* reference = (int32_t*)next;
				reference[0] = variable - next;
				((uint32_t*)next)[1] = fullPathLength;
				memcpy(variable, fullPath, fullPathLength);
				variable += (fullPathLength + 3) & ~((__SIZE_TYPE__)3);
			}
		} else if (width->bit == ATTR_CMN_ADDEDTIME) {
			// Linux stat does not expose arrival time in this directory.
			// Keep PACK_INVAL's zero placeholder; do not advertise ctime
			// as ADDEDTIME (chmod and other metadata updates change it).
		} else if (width->bit == ATTR_CMN_DATA_PROTECT_FLAGS) {
			if (availableCommon & ATTR_CMN_DATA_PROTECT_FLAGS)
				*((uint32_t*)next) = (uint32_t)darling_protection_class_of_mode(fileStat.st_mode);
		}
		next += width->width;
	}
	next = volume_pack(packedVolume, &volume, next, &variable);
	for (const struct attr_width* width = dir_attr_widths; width->bit != 0; ++width) {
		if (!(packedDir & width->bit))
			continue;
		if (width->bit == 0x00000001)
			// Darwin excludes synthetic dot links. Linux st_nlink counts
			// those, not directory hard links; use Darwin's fallback for
			// filesystems without a directory hard-link count.
			*((uint32_t*)next) = 1;
		else if (width->bit == ATTR_DIR_ENTRYCOUNT)
			memcpy(next, &directoryCount, sizeof(directoryCount));
		else if (width->bit == 0x00000004)
			*((uint32_t*)next) = mountStatus;
		else if (width->bit == ATTR_DIR_ALLOCSIZE)
			pack_uint64(next, (uint64_t)fileStat.st_blocks * 512);
		else if (width->bit == ATTR_DIR_IOBLOCKSIZE)
			*((uint32_t*)next) = (uint32_t)fileStat.st_blksize;
		else if (width->bit == ATTR_DIR_DATALENGTH)
			pack_uint64(next, (uint64_t)fileStat.st_size);
		next += width->width;
	}
	int64_t resourceLength = 0, resourceAllocation = 0;
	if (packedFile & (ATTR_FILE_RSRCLENGTH | ATTR_FILE_RSRCALLOCSIZE | ATTR_FILE_TOTALSIZE | ATTR_FILE_ALLOCSIZE)) {
		// the resource fork is an extended attribute, in the host's attributes or the AppleDouble file of the file
		struct xattr_target forkTarget;
#if HAS_PATH
		forkTarget.fd = -1;
		forkTarget.dfd = vc.dfd;
		forkTarget.path = vc.path;
		forkTarget.nofollow = (options & FSOPT_NOFOLLOW) != 0;
#else
		forkTarget.fd = fd;
		forkTarget.dfd = LINUX_AT_FDCWD;
		forkTarget.path = NULL;
		forkTarget.nofollow = 0;
#endif
		resourceLength = (int64_t)xattr_store_rsrc_length(&forkTarget);
		// The host does not report what its attribute space takes; the allocation of the fork is its length
		// rounded up to a block (as macOS reports 512-byte units on FAT and 4096-byte ones on APFS, the block
		// size of the file is used). Guess, see the placeholders below.
		if (resourceLength > 0) {
			int64_t block = fileStat.st_blksize > 0 ? (int64_t)fileStat.st_blksize : 4096;
			resourceAllocation = (resourceLength + block - 1) / block * block;
		}
	}
	for (const struct attr_width* width = file_attr_widths; width->bit != 0; ++width) {
		if (!(packedFile & width->bit))
			continue;
		if (width->bit == 0x00000001) {
			*((uint32_t*)next) = fileStat.st_nlink;
		} else if (width->bit == ATTR_FILE_TOTALSIZE) {
			// the size of all the forks: the data fork and the resource fork
			pack_uint64(next, (uint64_t)fileStat.st_size + (uint64_t)resourceLength);
		} else if (width->bit == ATTR_FILE_ALLOCSIZE) {
			// the space of all the forks
			pack_uint64(next, (uint64_t)fileStat.st_blocks * 512 + (uint64_t)resourceAllocation);
		} else if (width->bit == ATTR_FILE_IOBLOCKSIZE) {
			*((uint32_t*)next) = (uint32_t)fileStat.st_blksize;
		} else if (width->bit == ATTR_FILE_DEVTYPE) {
			*((uint32_t*)next) = (S_ISCHR(fileStat.st_mode) || S_ISBLK(fileStat.st_mode)) ?
				dev_linux_to_bsd(fileStat.st_rdev) : (uint32_t)fileStat.st_rdev;
		} else if (width->bit == 0x00000200) {
			pack_uint64(next, fileStat.st_size);
		} else if (width->bit == 0x00000400) {
			pack_uint64(next, (uint64_t)fileStat.st_blocks * 512);
		} else if (width->bit == ATTR_FILE_RSRCLENGTH) {
			memcpy(next, &resourceLength, sizeof(resourceLength));
		} else if (width->bit == ATTR_FILE_RSRCALLOCSIZE) {
			pack_uint64(next, (uint64_t)resourceAllocation);
		}
		next += width->width;
	}
	for (const struct attr_width* width = extended_attr_widths; width->bit != 0; ++width) {
		if (!(packedExtended & width->bit))
			continue;
		if (width->bit == 0x00000040)
			*((uint32_t*)next) = (uint32_t)fileStat.st_dev;
		else if (width->bit == ATTR_CMNEXT_RELPATH) {
			if (availableExtended & ATTR_CMNEXT_RELPATH)
				attribute_pack_string(next, &variable, relativePath, relativePathLength);
		} else if (width->bit == ATTR_CMNEXT_NOFIRMLINKPATH) {
			if (availableExtended & ATTR_CMNEXT_NOFIRMLINKPATH)
				attribute_pack_string(next, &variable, fullPath, canonicalPathLength);
		} else if (width->bit == ATTR_CMNEXT_LINKID) {
			// The host has no ID for each link: every link answers the ID of the object, which fsgetpath() takes.
			pack_uint64(next, fileStat.st_ino);
		} else if (width->bit == ATTR_CMNEXT_REALFSID) {
			unsigned long long fsid = guest_mount_fsid(fileStat.st_dev);
			((uint32_t*)next)[0] = (uint32_t)fsid;
			((uint32_t*)next)[1] = (uint32_t)(fsid >> 32);
		} else if (width->bit == ATTR_CMNEXT_RECURSIVE_GENCOUNT)
			// getattrlist(2): zero for a directory that does not maintain statistics; none does here
			pack_uint64(next, 0);
		else if (width->bit == 0x00000200)
			// Clone sharing, sync-root and purgeability flags are not
			// queried. Keep only PACK_INVAL's unknown-field placeholder.
			pack_uint64(next, 0);
		next += width->width;
	}
	*((uint32_t*)ourBuffer) = spaceNeeded;

	memcpy(attributeBuffer, ourBuffer, min(bufferSize, spaceNeeded));
	
	return 0;
}

#include "mountroot.h"

static int attribute_directory_mount_status(int fd, const char* path, uint32_t* status)
{
	int object = fd;
	if (path) {
		object = LINUX_SYSCALL(__NR_openat, fd, path,
			010000000 | LINUX_O_CLOEXEC | LINUX_O_NOFOLLOW, 0);
		if (object < 0) return errno_linux_to_bsd(object);
	}
	struct vchroot_expand_args guest = { .flags = VCHROOT_FOLLOW, .dfd = -100 };
	strcpy(guest.path, "/");
	int result = vchroot_expand(&guest);
	int guest_fd = -1, root_fd = -1;
	if (result >= 0) {
		guest_fd = LINUX_SYSCALL(__NR_openat, guest.dfd, guest.path,
			010000000 | LINUX_O_CLOEXEC, 0);
		result = guest_fd < 0 ? errno_linux_to_bsd(guest_fd) : 0;
	}
	if (result >= 0) {
		root_fd = attribute_open_volume_root(object, guest_fd);
		result = root_fd < 0 ? root_fd : 0;
	}
	if (result >= 0) {
		struct linux_stat object_stat, root_stat;
		long rv = attribute_fstat(object, &object_stat);
		if (rv >= 0) rv = attribute_fstat(root_fd, &root_stat);
		if (rv < 0) result = errno_linux_to_bsd(rv);
		else *status = object_stat.st_dev == root_stat.st_dev &&
			object_stat.st_ino == root_stat.st_ino ? 1 : 0;
	}
	if (root_fd >= 0) close_internal(root_fd);
	if (guest_fd >= 0) close_internal(guest_fd);
	if (path) close_internal(object);
	return result;
}

long FUNC_NAME(int fd,
#if HAS_PATH
	const char* path,
#endif
	struct xnu_attrlist* alist, void* buffer, __SIZE_TYPE__ size, unsigned long options)
{
	// Pure volume capability/availability queries need no root-object fields.
	if (!alist)
		return -EFAULT;
#if HAS_PATH
	if (!path)
		return -EFAULT;
#endif
	// ATTR_VOL_UUID and ATTR_VOL_NAME come from the volume root, whichever object was asked about.
	if (!alist->volattr || !((alist->commonattr & COMMON_SUPPORTED & 0x0027fff7U) || (alist->volattr & (ATTR_VOL_UUID | ATTR_VOL_NAME))))
		return attribute_get_object(fd,
#if HAS_PATH
			path,
#endif
			alist, buffer, size, options, 0);

	int object = fd, result;
	struct linux_stat st;
#if HAS_PATH
	struct vchroot_expand_args input;
	result = attribute_vchroot_expand(fd, path, options, &input);
	if (result < 0)
		return result;
	object = LINUX_SYSCALL(__NR_openat, input.dfd, input.path,
		010000000 | LINUX_O_CLOEXEC | ((options & FSOPT_NOFOLLOW) ? LINUX_O_NOFOLLOW : 0), 0);
	if (object < 0)
		return errno_linux_to_bsd(object);
#endif
	long stat_rv = attribute_fstat(object, &st);
	if (stat_rv < 0) {
#if HAS_PATH
		close_internal(object);
#endif
		return errno_linux_to_bsd(stat_rv);
	}
	int validation = attribute_validate_request_for_kind(alist, options, S_ISDIR(st.st_mode));
	if (validation < 0) {
#if HAS_PATH
		close_internal(object);
#endif
		return validation;
	}
	struct vchroot_expand_args guest = { .flags = VCHROOT_FOLLOW, .dfd = -100 };
	strcpy(guest.path, "/");
	result = vchroot_expand(&guest);
	int guest_fd = -1, root_fd = -1;
	if (result >= 0) {
		guest_fd = LINUX_SYSCALL(__NR_openat, guest.dfd, guest.path, 010000000 | LINUX_O_CLOEXEC, 0);
		result = guest_fd < 0 ? errno_linux_to_bsd(guest_fd) : 0;
	}
	if (result >= 0) {
		root_fd = attribute_open_volume_root(object, guest_fd);
		result = root_fd < 0 ? root_fd : 0;
	}
	if (guest_fd >= 0)
		close_internal(guest_fd);
#if HAS_PATH
	close_internal(object);
#endif
	if (result < 0)
		return result;
	long packed = attribute_get_object(root_fd,
#if HAS_PATH
		".",
#endif
		alist, buffer, size, options, 0);
	close_internal(root_fd);
	return packed;
}
