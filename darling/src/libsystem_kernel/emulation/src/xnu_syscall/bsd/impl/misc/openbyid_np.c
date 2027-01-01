/*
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

#include <darling/emulation/xnu_syscall/bsd/impl/misc/openbyid_np.h>

#include <stddef.h>
#include <stdint.h>
#include <sys/errno.h>

#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/impl/misc/fsgetpath.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/geteuid.h>

extern void* malloc(__SIZE_TYPE__ len);
extern void free(void* ptr);

#define OPENBYID_PATH_MAX 4096

#ifndef FSOPT_ISREALFSID
#define FSOPT_ISREALFSID 0x00000100
#endif

// openbyid_np() opens a file given its volume and object ID. Like XNU, it needs the superuser (EPERM otherwise),
// finds the object's path the way fsgetpath() does, and opens that path. An object fsgetpath() can't find fails
// with fsgetpath()'s error (ENOENT on a volume the guest sees, ENOTSUP otherwise).
long sys_openbyid_np(const void* fsid, const void* objid, int oflags)
{
	uint32_t fsid_copy[2];
	uint64_t objid_copy;
	char* path;
	long result;

	if (sys_geteuid() != 0)
		return -EPERM;
	if (fsid == NULL || objid == NULL)
		return -EFAULT;

	fsid_copy[0] = ((const uint32_t*) fsid)[0];
	fsid_copy[1] = ((const uint32_t*) fsid)[1];
	// an fsobj_id_t is two 32-bit words, object number first; XNU reads it as one 64-bit ID
	objid_copy = ((const uint32_t*) objid)[0] | ((uint64_t) ((const uint32_t*) objid)[1] << 32);

	path = (char*) malloc(OPENBYID_PATH_MAX);
	if (path == NULL)
		return -ENOMEM;

	result = sys_fsgetpath_ext(path, OPENBYID_PATH_MAX, fsid_copy, objid_copy, FSOPT_ISREALFSID);
	if (result >= 0)
		result = sys_open(path, oflags, 0);

	free(path);
	return result;
}
