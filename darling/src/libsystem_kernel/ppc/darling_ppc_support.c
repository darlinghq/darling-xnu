/*
 * Copyright (C) 2026 Lubos Dolezel
 *
 * The parts of the ppc slice of libsystem_kernel that the other slices get from their own sources (libsyscall's
 * machine dependent files, the commpage): the clock variants, no commpage, and the thread-specific data base.
 */
#include <stdint.h>
#include <stddef.h>
#include <sys/time.h>
#include <mach/mach_time.h>

uint64_t mach_continuous_time(void)
{
	return mach_absolute_time();
}

uint64_t mach_approximate_time(void)
{
	return mach_absolute_time();
}

uint64_t mach_continuous_approximate_time(void)
{
	return mach_absolute_time();
}

uint64_t _mach_continuous_time(uint64_t *abs_time, uint64_t *cont_time)
{
	uint64_t now = mach_absolute_time();
	if (abs_time) *abs_time = now;
	if (cont_time) *cont_time = now;
	return now;
}

uint64_t _mach_continuous_time_base(void)
{
	return 0;
}

// There is no commpage: a caller that gets -1 asks the kernel for the time instead.
int __commpage_gettimeofday(struct timeval *tp)
{
	return -1;
}

int __commpage_gettimeofday_internal(struct timeval *tp, uint64_t *tbr_out)
{
	return -1;
}

int __gettimeofday_with_mach(struct timeval *tp, struct timezone *tzp, uint64_t *mach_time)
{
	if (mach_time) *mach_time = mach_absolute_time();
	return gettimeofday(tp, tzp);
}

void _init_cpu_capabilities(void)
{
}

void sys_thread_set_tsd_base(void* ptr, int unk);

// The machine dependent call that tells the kernel the thread-specific data block (machdep call 3 on the other slices)
int __thread_set_tsd_base(void *tsd_base)
{
	sys_thread_set_tsd_base(tsd_base, 0);
	return 0;
}

// _pthread_set_self tells the kernel the thread-specific data block: ignored here, as __thread_set_tsd_base is
int _thread_set_tsd_base(void *tsd_base)
{
	return __thread_set_tsd_base(tsd_base);
}

// kdebug tracing has no consumer here: a trace point is accepted and dropped
int kdebug_trace(uint32_t debugid, uint64_t arg1, uint64_t arg2, uint64_t arg3, uint64_t arg4)
{
	return 0;
}

// There is no commpage to tell the boot time: 0 is "unknown"
uint64_t mach_boottime_usec(void)
{
	return 0;
}

// libplatform hands its optimised string functions to the kernel library at start up; this one keeps using the generic ones
int __libkernel_platform_init(const void *string_functions)
{
	return 0; // KERN_SUCCESS
}

// Whether the processor has AltiVec, which the GCC runtime asks when it saves and restores registers: the answer comes
// from the commpage (or sysctl hw.optional.altivec), neither of which exists yet, so no vector register is assumed
int _cpu_has_altivec = 0;
