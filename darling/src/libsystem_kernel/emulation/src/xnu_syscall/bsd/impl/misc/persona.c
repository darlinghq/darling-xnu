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

#include <darling/emulation/xnu_syscall/bsd/impl/misc/persona.h>

#include <stddef.h>
#include <stdint.h>
#include <sys/errno.h>

#include <darling/emulation/xnu_syscall/bsd/impl/unistd/geteuid.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getpid.h>

// The persona system call manages XNU's personas, identities a process can be spawned into. Darling has none:
// no persona exists and no process has one, and none can be made (that needs the persona management
// entitlement). The answers are those XNU gives in that state, including its privilege checks, so that a
// caller sees "no persona" (ESRCH) instead of a missing system call. macOS 10.14 had no persona support and
// answered every operation with ENOSYS; nothing could use it there.

#define PERSONA_OP_ALLOC 1
#define PERSONA_OP_PALLOC 2
#define PERSONA_OP_DEALLOC 3
#define PERSONA_OP_GET 4
#define PERSONA_OP_INFO 5
#define PERSONA_OP_PIDINFO 6
#define PERSONA_OP_FIND 7
#define PERSONA_OP_GETPATH 8
#define PERSONA_OP_FIND_BY_TYPE 9

#define PERSONA_ID_NONE ((uint32_t) -1)

// the leading fields of struct kpersona_info
struct persona_info_head
{
	uint32_t version;
	uint32_t persona_id;
	int32_t persona_type;
	uint32_t persona_gid;
	uint32_t persona_ngroups;
	uint32_t persona_groups[16];
	uint32_t persona_gmuid;
	char persona_name[];
};

static int persona_is_superuser(void)
{
	return sys_geteuid() == 0;
}

// INFO and GETPATH of a persona ID: the caller's own (it has none) is not found; another one is looked up only
// for the superuser, and does not exist either
static long persona_lookup_by_id(const uint32_t* idp)
{
	uint32_t id;

	if (idp == NULL)
		return -EFAULT;
	id = *idp;
	if (id != 0 && id != PERSONA_ID_NONE && !persona_is_superuser())
		return -EPERM;
	return -ESRCH;
}

static long persona_find(const struct persona_info_head* info, unsigned long* idlenp)
{
	int criteria = 0;

	if (idlenp == NULL || info == NULL)
		return -EFAULT;

	// version 1 is the structure of the public headers; macOS 26 accepts version 2 as well
	if (info->version != 1 && info->version != 2)
		return -EINVAL;

	if (info->persona_name[0] != '\0')
		criteria++;
	if (info->persona_id != PERSONA_ID_NONE)
		criteria++;
	if (info->persona_type > 0)
		criteria++;
	else if (info->persona_type < 0)
		return -EINVAL;

	// a search with no criterion is invalid and leaves the count as it was
	if (criteria == 0)
		return -EINVAL;

	*idlenp = 0;
	return -ESRCH;
}

long sys_persona(unsigned int operation, unsigned int flags, void* info, unsigned int* id, unsigned long* idlen,
		char* path)
{
	switch (operation)
	{
		case PERSONA_OP_ALLOC:
		case PERSONA_OP_PALLOC:
		case PERSONA_OP_DEALLOC:
			// these need the persona management entitlement
			return -EPERM;
		case PERSONA_OP_GET:
			// the calling thread has no persona; *id is left alone
			return -ESRCH;
		case PERSONA_OP_INFO:
			return persona_lookup_by_id(id);
		case PERSONA_OP_GETPATH:
			if (path == NULL)
				return -EINVAL;
			return persona_lookup_by_id(id);
		case PERSONA_OP_PIDINFO:
			if (id == NULL)
				return -EFAULT;
			if (!persona_is_superuser() && (int) *id != sys_getpid())
				return -EPERM;
			return -ESRCH;
		case PERSONA_OP_FIND:
		case PERSONA_OP_FIND_BY_TYPE:
			return persona_find((const struct persona_info_head*) info, idlen);
		default:
			return -ENOSYS;
	}
}
