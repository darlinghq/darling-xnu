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

#pragma once

#include <darlingserver/rpc.h>

// Returns nonzero when the port result is available, even if it is null.
// A zero return leaves the operation available for the ordinary RPC path.
int dserver_ring_get_port(dserver_callnum_t number, uint32_t* port);
void dserver_ring_postfork_child(void);
void dserver_ring_postfork_checkin(void);
void dserver_ring_thread_exit(void);
void dserver_ring_enable(void);
