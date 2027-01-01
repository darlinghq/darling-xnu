// Verifies getattrlist(2), fgetattrlist(2), and getattrlistat(2) without
// ATTR_CMN_RETURNED_ATTRS for all supported common, directory, file, and
// extended-common attributes, including missing-path ENOENT ordering and
// file/directory group exclusion.
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/vnode.h>
#include <unistd.h>

static int failures;

#define CHECK(cond) do { \
	if (!(cond)) { \
		printf("FAIL: %s (line %d, errno %d)\n", #cond, __LINE__, errno); \
		failures++; \
	} \
} while (0)

struct fileid_reply {
	uint32_t length;
	uint32_t objtype;
	uint32_t accessmask;
	uint64_t fileid;
	uint32_t linkcount;
} __attribute__((packed));

struct fullpath_reply {
	uint32_t length;
	uint32_t objtype;
	uint32_t accessmask;
	attrreference_t fullpath;
	uint32_t linkcount;
	char data[4096];
} __attribute__((packed));

struct fndrinfo_reply {
	uint32_t length;
	uint32_t objtype;
	uint8_t fndrinfo[32];
	uint32_t accessmask;
	uint64_t fileid;
} __attribute__((packed));

struct file_sizes_reply {
	uint32_t length;
	uint32_t owner;
	uint32_t group;
	uint32_t accessmask;
	uint32_t linkcount;
	uint64_t datalength;
	uint64_t dataallocsize;
	uint64_t rsrclength;
} __attribute__((packed));

struct dir_reply {
	uint32_t length;
	uint32_t objtype;
	uint32_t linkcount;
	uint32_t entrycount;
	uint32_t mountstatus;
} __attribute__((packed));

struct ext_reply {
	uint32_t length;
	uint32_t devid;
	uint32_t realdevid;
} __attribute__((packed));

static void test_regular_file(const char *dir, const char *file_path, const char *file_name)
{
	struct stat st;
	CHECK(stat(file_path, &st) == 0);

	// 1. Foundation atomic write pattern: OBJTYPE | ACCESSMASK | FILEID + FILE_LINKCOUNT
	struct attrlist list = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_OBJTYPE | ATTR_CMN_ACCESSMASK | ATTR_CMN_FILEID,
		.fileattr = ATTR_FILE_LINKCOUNT,
	};
	struct fileid_reply reply;
	memset(&reply, 0xaa, sizeof(reply));
	CHECK(getattrlist(file_path, &list, &reply, sizeof(reply), FSOPT_NOFOLLOW) == 0);
	CHECK(reply.length == sizeof(reply));
	CHECK(reply.objtype == VREG);
	CHECK(reply.accessmask == (uint32_t)st.st_mode);
	CHECK(reply.fileid == (uint64_t)st.st_ino);
	CHECK(reply.linkcount == (uint32_t)st.st_nlink);
	CHECK(reply.linkcount >= 1);

	// 2. Full path without ATTR_CMN_RETURNED_ATTRS
	struct attrlist fp_list = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_OBJTYPE | ATTR_CMN_ACCESSMASK | ATTR_CMN_FULLPATH,
		.fileattr = ATTR_FILE_LINKCOUNT,
	};
	struct fullpath_reply fp_reply;
	memset(&fp_reply, 0, sizeof(fp_reply));
	CHECK(getattrlist(file_path, &fp_list, &fp_reply, sizeof(fp_reply), FSOPT_NOFOLLOW) == 0);
	CHECK(fp_reply.objtype == VREG);
	CHECK(fp_reply.accessmask == (uint32_t)st.st_mode);
	CHECK(fp_reply.linkcount == (uint32_t)st.st_nlink);
	CHECK(fp_reply.fullpath.attr_dataoffset == (int32_t)(offsetof(struct fullpath_reply, data) - offsetof(struct fullpath_reply, fullpath)));
	CHECK(fp_reply.fullpath.attr_length > 1);
	const char *got_path = (const char *)&fp_reply.fullpath + fp_reply.fullpath.attr_dataoffset;
	if (fp_reply.fullpath.attr_length > 1 && fp_reply.fullpath.attr_dataoffset >= (int32_t)sizeof(attrreference_t)) {
		CHECK(got_path[fp_reply.fullpath.attr_length - 1] == '\0');
		CHECK(strlen(got_path) + 1 == fp_reply.fullpath.attr_length);
		CHECK(strstr(got_path, file_name) != NULL);
		CHECK(fp_reply.length >= offsetof(struct fullpath_reply, data) + fp_reply.fullpath.attr_length);
	} else {
		got_path = "";
	}

	// 3. fgetattrlist and getattrlistat without ATTR_CMN_RETURNED_ATTRS
	int dir_fd = open(dir, O_RDONLY | O_DIRECTORY);
	CHECK(dir_fd >= 0);
	int file_fd = openat(dir_fd, file_name, O_RDONLY);
	CHECK(file_fd >= 0);

	struct fileid_reply fd_reply;
	memset(&fd_reply, 0, sizeof(fd_reply));
	CHECK(fgetattrlist(file_fd, &list, &fd_reply, sizeof(fd_reply), 0) == 0);
	CHECK(memcmp(&fd_reply, &reply, sizeof(reply)) == 0);

	struct fullpath_reply fd_fp_reply;
	memset(&fd_fp_reply, 0, sizeof(fd_fp_reply));
	CHECK(fgetattrlist(file_fd, &fp_list, &fd_fp_reply, sizeof(fd_fp_reply), 0) == 0);
	const char *fd_got_path = (const char *)&fd_fp_reply.fullpath + fd_fp_reply.fullpath.attr_dataoffset;
	CHECK(strcmp(fd_got_path, got_path) == 0);

	struct fileid_reply at_reply;
	memset(&at_reply, 0, sizeof(at_reply));
	CHECK(getattrlistat(dir_fd, file_name, &list, &at_reply, sizeof(at_reply), FSOPT_NOFOLLOW) == 0);
	CHECK(memcmp(&at_reply, &reply, sizeof(reply)) == 0);

	struct fullpath_reply at_fp_reply;
	memset(&at_fp_reply, 0, sizeof(at_fp_reply));
	CHECK(getattrlistat(dir_fd, file_name, &fp_list, &at_fp_reply, sizeof(at_fp_reply), FSOPT_NOFOLLOW) == 0);
	const char *at_got_path = (const char *)&at_fp_reply.fullpath + at_fp_reply.fullpath.attr_dataoffset;
	CHECK(strcmp(at_got_path, got_path) == 0);

	close(file_fd);
	close(dir_fd);

	// 4. FinderInfo without ATTR_CMN_RETURNED_ATTRS must still occupy 32 bytes in-place
	struct attrlist fi_list = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_OBJTYPE | ATTR_CMN_FNDRINFO | ATTR_CMN_ACCESSMASK | ATTR_CMN_FILEID,
	};
	struct fndrinfo_reply fi_reply;
	memset(&fi_reply, 0x55, sizeof(fi_reply));
	CHECK(getattrlist(file_path, &fi_list, &fi_reply, sizeof(fi_reply), 0) == 0);
	CHECK(fi_reply.length == sizeof(fi_reply));
	CHECK(fi_reply.objtype == VREG);
	uint8_t zero32[32] = { 0 };
	CHECK(memcmp(fi_reply.fndrinfo, zero32, sizeof(zero32)) == 0);
	CHECK(fi_reply.accessmask == (uint32_t)st.st_mode);
	CHECK(fi_reply.fileid == (uint64_t)st.st_ino);

	// 5. File attributes (DATALENGTH, DATAALLOCSIZE, RSRCLENGTH) and UID/GID
	struct attrlist sz_list = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_OWNERID | ATTR_CMN_GRPID | ATTR_CMN_ACCESSMASK,
		.dirattr = ATTR_DIR_ENTRYCOUNT, // must be ignored on regular file
		.fileattr = ATTR_FILE_LINKCOUNT | ATTR_FILE_DATALENGTH | ATTR_FILE_DATAALLOCSIZE | ATTR_FILE_RSRCLENGTH,
	};
	struct file_sizes_reply sz_reply;
	memset(&sz_reply, 0xaa, sizeof(sz_reply));
	CHECK(getattrlist(file_path, &sz_list, &sz_reply, sizeof(sz_reply), 0) == 0);
	CHECK(sz_reply.length == sizeof(sz_reply));
	CHECK(sz_reply.owner == (uint32_t)st.st_uid);
	CHECK(sz_reply.group == (uint32_t)st.st_gid);
	CHECK(sz_reply.accessmask == (uint32_t)st.st_mode);
	CHECK(sz_reply.linkcount == (uint32_t)st.st_nlink);
	CHECK(sz_reply.datalength == (uint64_t)st.st_size);
	CHECK(sz_reply.dataallocsize == (uint64_t)st.st_blocks * 512ULL);
	CHECK(sz_reply.rsrclength == 0);

	// 6. Extended common attributes with FSOPT_ATTR_CMN_EXTENDED
	struct attrlist ext_list = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_DEVID,
		.forkattr = ATTR_CMNEXT_REALDEVID,
	};
	struct ext_reply ext_reply;
	memset(&ext_reply, 0, sizeof(ext_reply));
	CHECK(getattrlist(file_path, &ext_list, &ext_reply, sizeof(ext_reply), FSOPT_ATTR_CMN_EXTENDED) == 0);
	CHECK(ext_reply.length == sizeof(ext_reply));
	CHECK(ext_reply.devid == ext_reply.realdevid);

	// 7. Timestamps, flags, and user access without ATTR_CMN_RETURNED_ATTRS
	struct {
		uint32_t length;
		struct timespec crtime;
		struct timespec modtime;
		struct timespec chgtime;
		struct timespec acctime;
		uint32_t flags;
		uint32_t useraccess;
	} __attribute__((packed)) meta_reply;
	struct attrlist meta_list = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_CRTIME | ATTR_CMN_MODTIME | ATTR_CMN_CHGTIME |
			ATTR_CMN_ACCTIME | ATTR_CMN_FLAGS | ATTR_CMN_USERACCESS,
	};
	memset(&meta_reply, 0, sizeof(meta_reply));
	CHECK(getattrlist(file_path, &meta_list, &meta_reply, sizeof(meta_reply), 0) == 0);
	CHECK(meta_reply.length == sizeof(meta_reply));
	CHECK(meta_reply.modtime.tv_sec == st.st_mtime);
	CHECK((meta_reply.useraccess & R_OK) != 0);

	// 8. fgetattrlist with ATTR_CMN_USERACCESS, ATTR_CMN_NAME, ATTR_CMN_FSID, ATTR_CMN_OBJTAG
	int ufd = open(file_path, O_RDONLY);
	CHECK(ufd >= 0);
	if (ufd >= 0) {
		struct {
			uint32_t length;
			attrreference_t name;
			fsid_t fsid;
			fsobj_tag_t objtag;
			uint32_t useraccess;
			char data[256];
		} __attribute__((packed)) fd_meta;
		struct attrlist fd_meta_list = {
			.bitmapcount = ATTR_BIT_MAP_COUNT,
			.commonattr = ATTR_CMN_NAME | ATTR_CMN_FSID | ATTR_CMN_OBJTAG | ATTR_CMN_USERACCESS,
		};
		memset(&fd_meta, 0, sizeof(fd_meta));
		CHECK(fgetattrlist(ufd, &fd_meta_list, &fd_meta, sizeof(fd_meta), 0) == 0);
		if (fd_meta.name.attr_length > 0 && fd_meta.name.attr_dataoffset >= (int32_t)sizeof(attrreference_t)) {
			const char *got_name = (const char *)&fd_meta.name + fd_meta.name.attr_dataoffset;
			CHECK(strcmp(got_name, file_name) == 0);
		} else {
			CHECK(0);
		}
		CHECK(fd_meta.objtag == 16); // VT_HFS
		CHECK((fd_meta.useraccess & R_OK) != 0);
		close(ufd);
	}

	// 9. Cross-type dirattr unsupported bit on a regular file must be ignored
	struct attrlist cross_file = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_OBJTYPE,
		.dirattr = ATTR_DIR_ALLOCSIZE,
		.fileattr = ATTR_FILE_LINKCOUNT,
	};
	struct {
		uint32_t length;
		uint32_t objtype;
		uint32_t linkcount;
	} __attribute__((packed)) cross_file_reply;
	memset(&cross_file_reply, 0, sizeof(cross_file_reply));
	CHECK(getattrlist(file_path, &cross_file, &cross_file_reply, sizeof(cross_file_reply), 0) == 0);
	CHECK(cross_file_reply.length == sizeof(cross_file_reply));
	CHECK(cross_file_reply.objtype == VREG);
	CHECK(cross_file_reply.linkcount == (uint32_t)st.st_nlink);
}

static void test_directory_and_symlink(const char *dir, const char *file_path, const char *link_path)
{
	struct stat dst;
	CHECK(stat(dir, &dst) == 0);

	// Directory request with fileattr: fileattr must be omitted cleanly
	struct attrlist list = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_OBJTYPE | ATTR_CMN_ACCESSMASK | ATTR_CMN_FILEID,
		.fileattr = ATTR_FILE_LINKCOUNT,
	};
	struct {
		uint32_t length;
		uint32_t objtype;
		uint32_t accessmask;
		uint64_t fileid;
	} __attribute__((packed)) dir_only_reply;
	memset(&dir_only_reply, 0, sizeof(dir_only_reply));
	CHECK(getattrlist(dir, &list, &dir_only_reply, sizeof(dir_only_reply), FSOPT_NOFOLLOW) == 0);
	CHECK(dir_only_reply.length == sizeof(dir_only_reply));
	CHECK(dir_only_reply.objtype == VDIR);
	CHECK(dir_only_reply.accessmask == (uint32_t)dst.st_mode);
	CHECK(dir_only_reply.fileid == (uint64_t)dst.st_ino);

	// Directory attributes without ATTR_CMN_RETURNED_ATTRS
	struct attrlist d_list = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_OBJTYPE,
		.dirattr = ATTR_DIR_LINKCOUNT | ATTR_DIR_ENTRYCOUNT | ATTR_DIR_MOUNTSTATUS,
		.fileattr = ATTR_FILE_LINKCOUNT,
	};
	struct dir_reply d_reply;
	memset(&d_reply, 0, sizeof(d_reply));
	CHECK(getattrlist(dir, &d_list, &d_reply, sizeof(d_reply), 0) == 0);
	CHECK(d_reply.length == sizeof(d_reply));
	CHECK(d_reply.objtype == VDIR);
	CHECK(d_reply.linkcount == 1);
	CHECK(d_reply.entrycount == 2); // file + symlink
	CHECK(d_reply.mountstatus == 0);

	// Symlink with FSOPT_NOFOLLOW vs follow
	struct fileid_reply sym_reply;
	struct stat lst;
	CHECK(lstat(link_path, &lst) == 0);
	memset(&sym_reply, 0, sizeof(sym_reply));
	CHECK(getattrlist(link_path, &list, &sym_reply, sizeof(sym_reply), FSOPT_NOFOLLOW) == 0);
	CHECK(sym_reply.objtype == VLNK);
	CHECK(sym_reply.fileid == (uint64_t)lst.st_ino);

	struct stat fst;
	CHECK(stat(file_path, &fst) == 0);
	memset(&sym_reply, 0, sizeof(sym_reply));
	CHECK(getattrlist(link_path, &list, &sym_reply, sizeof(sym_reply), 0) == 0);
	CHECK(sym_reply.objtype == VREG);
	CHECK(sym_reply.fileid == (uint64_t)fst.st_ino);

	// Dangling symlink with FSOPT_NOFOLLOW succeeds, without FSOPT_NOFOLLOW returns ENOENT
	char broken_path[512];
	snprintf(broken_path, sizeof(broken_path), "%s/broken.link", dir);
	CHECK(symlink("nonexistent-target", broken_path) == 0);
	struct stat blst;
	CHECK(lstat(broken_path, &blst) == 0);
	memset(&sym_reply, 0, sizeof(sym_reply));
	CHECK(getattrlist(broken_path, &list, &sym_reply, sizeof(sym_reply), FSOPT_NOFOLLOW) == 0);
	CHECK(sym_reply.objtype == VLNK);
	CHECK(sym_reply.fileid == (uint64_t)blst.st_ino);
	errno = 0;
	CHECK(getattrlist(broken_path, &list, &sym_reply, sizeof(sym_reply), 0) == -1);
	CHECK(errno == ENOENT);
	unlink(broken_path);

	// Cross-type fileattr unsupported bit on a directory must be ignored
	struct attrlist cross_dir = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_OBJTYPE,
		.dirattr = ATTR_DIR_ENTRYCOUNT,
		.fileattr = ATTR_FILE_FORKCOUNT,
	};
	struct {
		uint32_t length;
		uint32_t objtype;
		uint32_t entrycount;
	} __attribute__((packed)) cross_dir_reply;
	memset(&cross_dir_reply, 0, sizeof(cross_dir_reply));
	CHECK(getattrlist(dir, &cross_dir, &cross_dir_reply, sizeof(cross_dir_reply), 0) == 0);
	CHECK(cross_dir_reply.length == sizeof(cross_dir_reply));
	CHECK(cross_dir_reply.objtype == VDIR);
	CHECK(cross_dir_reply.entrycount == 2);

	// ATTR_CMN_NAME on "/" must return "/" rather than a host prefix basename
	struct attrlist root_name_list = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_NAME,
	};
	struct {
		uint32_t length;
		attrreference_t name;
		char data[256];
	} __attribute__((packed)) root_name_reply;
	memset(&root_name_reply, 0, sizeof(root_name_reply));
	CHECK(getattrlist("/", &root_name_list, &root_name_reply, sizeof(root_name_reply), 0) == 0);
	if (root_name_reply.name.attr_length > 0 && root_name_reply.name.attr_dataoffset >= (int32_t)sizeof(attrreference_t)) {
		const char *rname = (const char *)&root_name_reply.name + root_name_reply.name.attr_dataoffset;
		CHECK(strcmp(rname, "/") == 0);
	} else {
		CHECK(0);
	}
}

static void test_errors(const char *dir, const char *file_path)
{
	char missing[512];
	snprintf(missing, sizeof(missing), "%s/does-not-exist", dir);

	uint8_t buf[256];
	struct attrlist list = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_OBJTYPE | ATTR_CMN_ACCESSMASK | ATTR_CMN_FILEID,
		.fileattr = ATTR_FILE_LINKCOUNT,
	};
	errno = 0;
	CHECK(getattrlist(missing, &list, buf, sizeof(buf), FSOPT_NOFOLLOW) == -1);
	CHECK(errno == ENOENT);

	// Missing path with unsupported bit must still report ENOENT, not ENOTSUP
	struct attrlist unsup = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_DOCUMENT_ID,
	};
	errno = 0;
	CHECK(getattrlist(missing, &unsup, buf, sizeof(buf), 0) == -1);
	CHECK(errno == ENOENT);

	// Unsupported bits on an existing path must report ENOTSUP
	errno = 0;
	CHECK(getattrlist(file_path, &unsup, buf, sizeof(buf), FSOPT_ATTR_CMN_EXTENDED) == -1);
	CHECK(errno == ENOTSUP);

	struct attrlist unsup_file = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.fileattr = ATTR_FILE_FORKCOUNT,
	};
	errno = 0;
	CHECK(getattrlist(file_path, &unsup_file, buf, sizeof(buf), 0) == -1);
	CHECK(errno == ENOTSUP);

	struct attrlist unsup_ext = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.forkattr = ATTR_CMNEXT_CLONEID,
	};
	errno = 0;
	CHECK(getattrlist(file_path, &unsup_ext, buf, sizeof(buf), FSOPT_ATTR_CMN_EXTENDED) == -1);
	CHECK(errno == ENOTSUP);

	// Invalid request errors
	errno = 0;
	CHECK(getattrlist(file_path, &unsup_ext, buf, sizeof(buf), 0) == -1);
	CHECK(errno == EINVAL);

	errno = 0;
	CHECK(getattrlist(file_path, &list, buf, sizeof(buf), FSOPT_PACK_INVAL_ATTRS) == -1);
	CHECK(errno == EINVAL);

	struct attrlist bad_count = { .bitmapcount = 4, .commonattr = ATTR_CMN_OBJTYPE };
	errno = 0;
	CHECK(getattrlist(file_path, &bad_count, buf, sizeof(buf), 0) == -1);
	CHECK(errno == EINVAL);

	struct attrlist bad_vol = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_FILEID,
		.volattr = ATTR_VOL_INFO | ATTR_VOL_NAME,
	};
	errno = 0;
	CHECK(getattrlist(file_path, &bad_vol, buf, sizeof(buf), 0) == -1);
	CHECK(errno == EINVAL);

	// Bad fd for fgetattrlist
	errno = 0;
	CHECK(fgetattrlist(-1, &list, buf, sizeof(buf), 0) == -1);
	CHECK(errno == EBADF);

	// Buffer too small for length field
	errno = 0;
	CHECK(getattrlist(file_path, &list, buf, 3, 0) == -1);
	CHECK(errno == ERANGE);

	errno = 0;
	CHECK(getattrlist(file_path, NULL, buf, sizeof(buf), 0) == -1);
	CHECK(errno == EFAULT);

	errno = 0;
	CHECK(getattrlist(NULL, &list, buf, sizeof(buf), 0) == -1);
	CHECK(errno == EFAULT);

	// Missing path with getattrlistat and with volattr must return ENOENT
	int dfd = open(dir, O_RDONLY | O_DIRECTORY);
	CHECK(dfd >= 0);
	if (dfd >= 0) {
		errno = 0;
		CHECK(getattrlistat(dfd, "does-not-exist", &unsup, buf, sizeof(buf), 0) == -1);
		CHECK(errno == ENOENT);
		close(dfd);
	}
	struct attrlist vol_missing = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.volattr = ATTR_VOL_INFO | ATTR_VOL_NAME,
	};
	errno = 0;
	CHECK(getattrlist(missing, &vol_missing, buf, sizeof(buf), 0) == -1);
	CHECK(errno == ENOENT);

	// Overlong path must fail with ENAMETOOLONG rather than overflowing
	char overlong[4100];
	memset(overlong, 'a', sizeof(overlong) - 1);
	overlong[0] = '/';
	overlong[sizeof(overlong) - 1] = '\0';
	errno = 0;
	CHECK(getattrlist(overlong, &list, buf, sizeof(buf), 0) == -1);
	CHECK(errno == ENAMETOOLONG);
}

static void test_returned_truncation_volume_and_bulk(const char *dir, const char *file_path, const char *file_name)
{
	struct stat st;
	CHECK(stat(file_path, &st) == 0);

	// 1. Truncated buffer (8 bytes) without ATTR_CMN_RETURNED_ATTRS
	struct attrlist list = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_OBJTYPE | ATTR_CMN_ACCESSMASK | ATTR_CMN_FILEID,
		.fileattr = ATTR_FILE_LINKCOUNT,
	};
	uint8_t small_buf[16];
	memset(small_buf, 0xdd, sizeof(small_buf));
	CHECK(getattrlist(file_path, &list, small_buf, 8, 0) == 0);
	uint32_t full_len = 0, first_val = 0;
	memcpy(&full_len, small_buf, 4);
	memcpy(&first_val, small_buf + 4, 4);
	CHECK(full_len == sizeof(struct fileid_reply));
	CHECK(first_val == VREG);
	CHECK(small_buf[8] == 0xdd);

	// 2. ATTR_CMN_RETURNED_ATTRS still omits all-zero FinderInfo without FSOPT_PACK_INVAL_ATTRS
	struct attrlist ret_fi_list = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_OBJTYPE | ATTR_CMN_FNDRINFO | ATTR_CMN_ACCESSMASK,
	};
	struct {
		uint32_t length;
		attribute_set_t returned;
		uint32_t objtype;
		uint32_t accessmask;
		uint8_t pad[32];
	} __attribute__((packed)) ret_fi_reply;
	memset(&ret_fi_reply, 0, sizeof(ret_fi_reply));
	CHECK(getattrlist(file_path, &ret_fi_list, &ret_fi_reply, sizeof(ret_fi_reply), 0) == 0);
	CHECK(ret_fi_reply.length == sizeof(ret_fi_reply));
	CHECK(ret_fi_reply.returned.commonattr == (ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_OBJTYPE | ATTR_CMN_ACCESSMASK));
	CHECK(ret_fi_reply.objtype == VREG);
	CHECK(ret_fi_reply.accessmask == (uint32_t)st.st_mode);

	// 3. Volume + common OBJTYPE without ATTR_CMN_RETURNED_ATTRS (OBJTYPE packs 0 = VNON)
	struct attrlist vol_list = {
		.bitmapcount = ATTR_BIT_MAP_COUNT,
		.commonattr = ATTR_CMN_OBJTYPE,
		.volattr = ATTR_VOL_INFO | ATTR_VOL_NAME,
	};
	struct {
		uint32_t length;
		uint32_t objtype;
		attrreference_t volname;
		char data[1024];
	} __attribute__((packed)) vol_reply;
	memset(&vol_reply, 0xaa, sizeof(vol_reply));
	CHECK(getattrlist("/", &vol_list, &vol_reply, sizeof(vol_reply), 0) == 0);
	CHECK(vol_reply.objtype == 0);
	CHECK(vol_reply.volname.attr_length > 1);

	// 4. getattrlistbulk still succeeds
	int dir_fd = open(dir, O_RDONLY | O_DIRECTORY);
	CHECK(dir_fd >= 0);
	if (dir_fd >= 0) {
		struct attrlist bulk_list = {
			.bitmapcount = ATTR_BIT_MAP_COUNT,
			.commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_NAME | ATTR_CMN_OBJTYPE | ATTR_CMN_FILEID,
			.fileattr = ATTR_FILE_LINKCOUNT,
		};
		char bulk_buf[2048];
		int n = getattrlistbulk(dir_fd, &bulk_list, bulk_buf, sizeof(bulk_buf), 0);
		CHECK(n == 2);
		int saw_file = 0;
		char *cur = bulk_buf;
		for (int i = 0; i < n; i++) {
			uint32_t rec_len = 0;
			attribute_set_t ret_set;
			attrreference_t name_ref;
			memcpy(&rec_len, cur, 4);
			memcpy(&ret_set, cur + 4, sizeof(ret_set));
			memcpy(&name_ref, cur + 24, sizeof(name_ref));
			const char *name = cur + 24 + name_ref.attr_dataoffset;
			if (strcmp(name, file_name) == 0) {
				saw_file = 1;
				CHECK(ret_set.commonattr == (ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_NAME | ATTR_CMN_OBJTYPE | ATTR_CMN_FILEID));
				CHECK(ret_set.fileattr == ATTR_FILE_LINKCOUNT);
			}
			cur += rec_len;
		}
		CHECK(saw_file);
		close(dir_fd);
	}
}

int main(void)
{
	char tmpl[] = "/tmp/getattrlist-no-ret-XXXXXX";
	char *dir = mkdtemp(tmpl);
	CHECK(dir != NULL);
	if (!dir)
		return 1;

	char file_path[512];
	char link_path[512];
	snprintf(file_path, sizeof(file_path), "%s/sample.txt", dir);
	snprintf(link_path, sizeof(link_path), "%s/sample.link", dir);

	int fd = open(file_path, O_CREAT | O_WRONLY | O_TRUNC, 0640);
	CHECK(fd >= 0);
	if (fd >= 0) {
		const char payload[] = "hello getattrlist";
		CHECK(write(fd, payload, sizeof(payload) - 1) == (ssize_t)(sizeof(payload) - 1));
		close(fd);
	}
	CHECK(symlink("sample.txt", link_path) == 0);

	test_regular_file(dir, file_path, "sample.txt");
	test_directory_and_symlink(dir, file_path, link_path);
	test_errors(dir, file_path);
	test_returned_truncation_volume_and_bulk(dir, file_path, "sample.txt");

	unlink(link_path);
	unlink(file_path);
	rmdir(dir);

	if (failures)
		return 1;
	puts("PASS: getattrlist without ATTR_CMN_RETURNED_ATTRS");
	return 0;
}
