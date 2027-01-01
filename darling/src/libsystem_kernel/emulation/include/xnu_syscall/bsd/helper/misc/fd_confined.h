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

#ifndef DARLING_EMULATION_FD_CONFINED_H
#define DARLING_EMULATION_FD_CONFINED_H

// F_SETCONFINED and F_GETCONFINED: whether the open file behind a descriptor
// is "confined" to the process. See fd_confined.c.

// F_SETCONFINED. Returns 0 or a negative Darwin errno.
long fd_confined_set(int fd, long arg);

// F_GETCONFINED. Returns 1 or 0, or a negative Darwin errno.
long fd_confined_get(int fd);

// Descriptor bookkeeping: close (called before the descriptor is closed) and
// dup/dup2/F_DUPFD (called after newfd was created; newfd shares oldfd's open
// file and so its state).
void fd_confined_close(int fd);
void fd_confined_dup(int oldfd, int newfd);

#endif // DARLING_EMULATION_FD_CONFINED_H
