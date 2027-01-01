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

#ifndef _BINPREF_H
#define _BINPREF_H

#include <stddef.h>
#include <mach/machine.h>

// The architecture preferences of posix_spawn (posix_spawnattr_setbinpref_np) and the exec affinity of a process
// (sysctl.proc_exec_affinity). See binpref.c.

#define BINPREF_COUNT 4

// The part of a file that binpref_check_header() needs, enough for the table of 50 architectures.
#define BINPREF_HEADER_SIZE 1024

// Whether starting a file whose first bytes are header[0..length) honours the preferences prefs (a list of
// BINPREF_COUNT cpu types that ends at its first 0; the first entry is not 0). Returns 0, or -EBADARCH if the file is
// universal and none of the listed architectures is in it. Any other file is accepted.
int binpref_check_header(const unsigned char* header, size_t length, const cpu_type_t prefs[BINPREF_COUNT]);

// Opens a program to read its header; execute permission is enough, as on macOS. Returns a descriptor or a BSD error.
int sys_open_program(const char* path);

// The same for the file at path. A file that cannot be read is accepted: the exec reports it.
int binpref_check_file(const char* path, const cpu_type_t prefs[BINPREF_COUNT]);

// The exec affinity of this process: the architecture of a universal binary that the programs it starts prefer, or 0
// for none. Set: returns the previous value. A child made by fork has the value of its parent.
cpu_type_t exec_affinity_get(void);
cpu_type_t exec_affinity_set(cpu_type_t type);

// Fills prefs with the preference list that makes a start honour the exec affinity: the architecture, then
// CPU_TYPE_ANY, which leaves the other architectures to the regular order. Returns 0 if there is no affinity.
int exec_affinity_prefs(cpu_type_t prefs[BINPREF_COUNT]);

#endif // _BINPREF_H
