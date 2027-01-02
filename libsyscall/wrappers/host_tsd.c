/* SPDX-License-Identifier: GPL-3.0-only */

// The macOS host build only: where the guest's TSD base is, as a byte offset from the host thread pointer to a
// host pthread key slot. Whoever loads the library sets it before the first TSD access; see os/tsd.h.
// Unset is 1UL << 55: thread pointer plus that faults on arm64 and x86_64. ~0UL would read just below the thread
// pointer and get an address that may be mapped, and 1UL << 63 is dropped by arm64's ignored top byte.
__attribute__((visibility("default"))) unsigned long __darling_tsd_slot_offset = 1UL << 55;
