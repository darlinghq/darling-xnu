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

// getattrlist(2): where ATTR_VOL_ATTRIBUTES lands among the other volume attributes. The reply packs volume attributes
// in the order getattrlist(2) describes them, which is not the order of their bits: observed on macOS 26.7.3,
// ATTR_VOL_MOUNTEXTFLAGS, ATTR_VOL_QUOTA_SIZE and ATTR_VOL_RESERVED_SIZE come before ATTR_VOL_ATTRIBUTES, and
// ATTR_VOL_FSTYPENAME, ATTR_VOL_FSSUBTYPE and ATTR_VOL_OWNER after it, in that order. A caller that asks for the
// attribute support masks together with the file system name reads garbage when the order is wrong. An optional first
// argument is the directory whose volume is tested.
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/mount.h>
#include <unistd.h>

static int failures;

#define CHECK(cond) do { \
	if (!(cond)) { \
		printf("FAIL %d: %s (errno %d)\n", __LINE__, #cond, errno); \
		failures++; \
	} \
} while (0)

static int volume_attrs(const char* path, attrgroup_t vol, void* buffer, size_t size)
{
	struct attrlist list;

	memset(&list, 0, sizeof(list));
	list.bitmapcount = ATTR_BIT_MAP_COUNT;
	list.volattr = ATTR_VOL_INFO | vol;
	memset(buffer, 0, size);
	return getattrlist(path, &list, buffer, size, 0);
}

#pragma pack(push, 4)
struct attributes_reply {
	uint32_t length;
	vol_attributes_attr_t attributes;
};

// the order macOS packs them in
struct attributes_names_reply {
	uint32_t length;
	vol_attributes_attr_t attributes;
	attrreference_t fstypename;
	uint32_t fssubtype;
	uint32_t owner;
	char names[MFSTYPENAMELEN];
};

struct extflags_attributes_reply {
	uint32_t length;
	uint32_t mountextflags;
	vol_attributes_attr_t attributes;
};

struct names_reply {
	uint32_t length;
	attrreference_t fstypename;
	uint32_t fssubtype;
	uint32_t owner;
	char names[MFSTYPENAMELEN];
};
#pragma pack(pop)

static void test_order(const char* path)
{
	struct statfs fs;
	struct attributes_reply alone;
	struct attributes_names_reply both;
	struct extflags_attributes_reply ext;
	struct names_reply names;

	printf("  volume %s\n", path);
	CHECK(statfs(path, &fs) == 0);

	CHECK(volume_attrs(path, ATTR_VOL_ATTRIBUTES, &alone, sizeof(alone)) == 0);
	CHECK(alone.length == sizeof(alone));
	CHECK(alone.attributes.validattr.volattr & ATTR_VOL_ATTRIBUTES);

	CHECK(volume_attrs(path, ATTR_VOL_ATTRIBUTES | ATTR_VOL_FSTYPENAME | ATTR_VOL_FSSUBTYPE | ATTR_VOL_OWNER,
		&both, sizeof(both)) == 0);
	CHECK(memcmp(&both.attributes, &alone.attributes, sizeof(alone.attributes)) == 0);
	CHECK(both.fssubtype == fs.f_fssubtype);
	CHECK(both.owner == fs.f_owner);
	CHECK(both.fstypename.attr_length == strlen(fs.f_fstypename) + 1);
	CHECK(both.fstypename.attr_dataoffset > 0 &&
		(char*) &both.fstypename + both.fstypename.attr_dataoffset + both.fstypename.attr_length <= (char*) (&both + 1));
	if (both.fstypename.attr_dataoffset > 0 && both.fstypename.attr_length <= sizeof(both.names))
		CHECK(strcmp((char*) &both.fstypename + both.fstypename.attr_dataoffset, fs.f_fstypename) == 0);

	// the three names alone, so that the reply above is checked against the same values without ATTRIBUTES
	CHECK(volume_attrs(path, ATTR_VOL_FSTYPENAME | ATTR_VOL_FSSUBTYPE | ATTR_VOL_OWNER, &names, sizeof(names)) == 0);
	CHECK(names.fssubtype == both.fssubtype);
	CHECK(names.owner == both.owner);
	CHECK(names.fstypename.attr_length == both.fstypename.attr_length);

	CHECK(volume_attrs(path, ATTR_VOL_ATTRIBUTES | ATTR_VOL_MOUNTEXTFLAGS, &ext, sizeof(ext)) == 0);
	CHECK(ext.length == sizeof(ext));
	CHECK(memcmp(&ext.attributes, &alone.attributes, sizeof(alone.attributes)) == 0);
}

int main(int argc, char** argv)
{
	const char* dir = argc > 1 ? argv[1] : "/tmp";

	printf("test_order\n");
	test_order(dir);
	test_order("/");
	if (failures) {
		printf("%d check(s) failed\n", failures);
		return 1;
	}
	printf("PASS: getattrlist volume attribute order\n");
	return 0;
}
