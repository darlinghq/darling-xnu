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

#ifndef LINUX_ACCESS_EXTENDED_H
#define LINUX_ACCESS_EXTENDED_H

#include <stddef.h>

long sys_access_extended(const void* entries, size_t size, int* results, unsigned int uid);
// faccessat() with at least one extended right in `rights`
long sys_faccessat_rights(int fd, const char* filename, int rights, int flag);

#endif // LINUX_ACCESS_EXTENDED_H
