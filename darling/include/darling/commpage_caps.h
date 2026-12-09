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

#ifndef _DARLING_COMMPAGE_CAPS_H
#define _DARLING_COMMPAGE_CAPS_H

// Darling addition, not part of Apple's commpage: capability bits of Darling's own, in the 64-bit capabilities word
// of the commpage (_COMM_PAGE_CPU_CAPABILITIES64) next to Apple's. The bit chosen is one that Apple's
// cpu_capabilities.h leaves unused. Private to Darling's components (mldr, arch, Launch Services); not for the SDK.

// mldr runs PowerPC programs (its PowerPC backend is built in), so the PowerPC half of a universal binary can run
#define DARLING_COMMPAGE_CAP_PPC_GUEST 0x2000000000000000ULL

#endif // _DARLING_COMMPAGE_CAPS_H
