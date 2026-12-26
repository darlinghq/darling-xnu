/*
This file is part of Darling.

Copyright (C) 2026 Lubos Dolezel

Darling is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Darling is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Darling.  If not, see <http://www.gnu.org/licenses/>.
*/
#ifndef DARLING_EMULATION_HELPER_DOT_NAME_H
#define DARLING_EMULATION_HELPER_DOT_NAME_H

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

// rmdir(2) and rename(2) refuse a path whose last component is "." (rename also "..") with EINVAL, after the path has
// been found (a missing one is ENOENT). Expanding the path for Linux resolves such a component away, so the calls
// check the name as the program gave it.

// The number of dots when the last component of path (trailing slashes ignored) is "." or "..", else 0.
static inline int darling_last_component_dots(const char* path)
{
	unsigned long end = 0;

	while (path[end])
		end++;
	while (end > 0 && path[end - 1] == '/')
		end--;
	if (end > 0 && path[end - 1] == '.')
	{
		if (end == 1 || path[end - 2] == '/')
			return 1;
		if (path[end - 2] == '.' && (end == 2 || path[end - 3] == '/'))
			return 2;
	}
	return 0;
}

// The error for such a call: what looking the expanded path up fails with, else EINVAL.
static inline long darling_refuse_dot_name(int dfd, const char* expanded)
{
	struct linux_stat st;
	int ret;

#if defined(__NR_newfstatat)
	ret = LINUX_SYSCALL(__NR_newfstatat, dfd, expanded, &st, 0);
#else
	ret = LINUX_SYSCALL(__NR_fstatat64, dfd, expanded, &st, 0);
#endif
	return ret < 0 ? errno_linux_to_bsd(ret) : -22 /* EINVAL */;
}

#endif
