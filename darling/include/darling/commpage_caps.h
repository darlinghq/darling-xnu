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

// Apple's arm64 capability word has no bit to spare, so what Darling says about an arm64 comm page is a byte of its
// own, at this offset from _COMM_PAGE64_BASE_ADDRESS. It is zero unless mldr sets bits in it.
#define DARLING_COMMPAGE_ARM64_GUESTS_OFFSET 0xff8
// where that byte is, for readers; 0xFFFFFC000 is the arm64 _COMM_PAGE64_BASE_ADDRESS
#define DARLING_COMMPAGE_ARM64_GUESTS_ADDRESS (0x0000000FFFFFC000ULL + DARLING_COMMPAGE_ARM64_GUESTS_OFFSET)

// x86_64 programs cannot run here: the build has no emulator for them, or the kernel's address space is too small
#define DARLING_COMMPAGE_ARM64_NO_X86_64 0x01
// i386 programs cannot run here: the build has no emulator for them
#define DARLING_COMMPAGE_ARM64_NO_I386 0x02
// mldr runs PowerPC programs
#define DARLING_COMMPAGE_ARM64_PPC_GUEST 0x04
// with NO_X86_64: the cause is the host kernel's address space
#define DARLING_COMMPAGE_ARM64_SMALL_ADDRESS_SPACE 0x08

#endif // _DARLING_COMMPAGE_CAPS_H
