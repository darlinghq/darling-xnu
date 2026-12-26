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
// of the commpage (_COMM_PAGE_CPU_CAPABILITIES64) next to Apple's. These bits are unused in Apple's
// cpu_capabilities.h and private to Darling's components (mldr, arch, Launch Services).

// x86 comm page bits only: in Apple's arm64 comm page the same bits are kHasFeatSME2p1 and kHasFeatSME2.
#if defined(__x86_64__) || defined(__i386__)

// mldr runs PowerPC programs (its PowerPC backend is built in), so the PowerPC half of a universal binary can run
#define DARLING_COMMPAGE_CAP_PPC_GUEST 0x2000000000000000ULL

// mldr can run an ARM64 slice on an x86-64 host through Dynarmic.
#define DARLING_COMMPAGE_CAP_ARM64_GUEST 0x1000000000000000ULL

#endif // __x86_64__ || __i386__

#endif // _DARLING_COMMPAGE_CAPS_H
