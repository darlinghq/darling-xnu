#ifndef _MACH_TIME_H
#define _MACH_TIME_H

#include <mach/mach_time.h>
#include <mach/kern_return.h>
#include <stdint.h>

// The mach time unit seen by guest code. An arm64 Mac counts mach_absolute_time() in ticks of a
// 24 MHz clock and reports the timebase 125/3, and arm64 code relies on it (the Swift runtime
// hard-codes it to turn a deadline in nanoseconds into a dispatch_time_t). Anything else counts
// nanoseconds. The emulation, darlingserver and Linux all work in nanoseconds: convert at
// the boundary, with darling_monotonic_ns() for time that is only used inside the emulation.
#if defined(__aarch64__)
#	define DARLING_MACH_TIMEBASE_NUMER 125u
#	define DARLING_MACH_TIMEBASE_DENOM 3u
#elif defined(__ppc__)
// A PowerPC Mac counts mach_absolute_time() in ticks of its time base, which mftb reads, and reports
// their length through mach_timebase_info. mldr's time base runs at 25 MHz on CLOCK_MONOTONIC (the
// commpage's _COMM_PAGE_TIMEBASE_NS is 40).
#	define DARLING_MACH_TIMEBASE_NUMER 40u
#	define DARLING_MACH_TIMEBASE_DENOM 1u
#else
#	define DARLING_MACH_TIMEBASE_NUMER 1u
#	define DARLING_MACH_TIMEBASE_DENOM 1u
#endif

// CLOCK_MONOTONIC in nanoseconds: mach_absolute_time() in the unit of the emulation
uint64_t darling_monotonic_ns(void);

// A deadline in mach time as nanoseconds, rounded up: a wait that ends at the deadline must not
// end while mach_absolute_time() still reads one tick less. "Never" (the largest value) stays one.
static inline uint64_t darling_mach_to_ns(uint64_t mach)
{
#if DARLING_MACH_TIMEBASE_NUMER != DARLING_MACH_TIMEBASE_DENOM
	// 64-bit parts, so that no 128-bit division (a libgcc call) is needed
	uint64_t whole = mach / DARLING_MACH_TIMEBASE_DENOM;
	uint64_t rest = mach % DARLING_MACH_TIMEBASE_DENOM;
	uint64_t rest_ns = (rest * DARLING_MACH_TIMEBASE_NUMER + DARLING_MACH_TIMEBASE_DENOM - 1) / DARLING_MACH_TIMEBASE_DENOM;

	if (whole > (UINT64_MAX - rest_ns) / DARLING_MACH_TIMEBASE_NUMER)
		return UINT64_MAX;
	return whole * DARLING_MACH_TIMEBASE_NUMER + rest_ns;
#else
	return mach;
#endif
}

// Nanoseconds as mach time, rounded down
static inline uint64_t darling_ns_to_mach(uint64_t ns)
{
#if DARLING_MACH_TIMEBASE_NUMER != DARLING_MACH_TIMEBASE_DENOM
	uint64_t whole = ns / DARLING_MACH_TIMEBASE_NUMER;
	uint64_t rest = ns % DARLING_MACH_TIMEBASE_NUMER;

	return whole * DARLING_MACH_TIMEBASE_DENOM + rest * DARLING_MACH_TIMEBASE_DENOM / DARLING_MACH_TIMEBASE_NUMER;
#else
	return ns;
#endif
}

kern_return_t mach_timebase_info_trap_impl(mach_timebase_info_t info);
kern_return_t mach_wait_until_impl(uint64_t deadline);

#endif // _MACH_TIME_H
