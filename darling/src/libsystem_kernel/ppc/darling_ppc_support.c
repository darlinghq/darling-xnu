/*
 * Copyright (C) 2026 Lubos Dolezel
 *
 * The parts of the ppc slice of libsystem_kernel that the Linux translation layer provides on the Intel and
 * arm64 slices (emulation/), which has no ppc counterpart yet: a clock from the time base register, the
 * initialisers that set that layer up (nothing to set up here), no commpage, and no vouchers.
 */
#include <stdint.h>
#include <stddef.h>
#include <sys/time.h>
#include <mach/mach_time.h>

uint64_t mach_absolute_time(void)
{
	// The 64-bit time base is read in two halves: the upper half is read again to catch a carry in between.
	uint32_t upper, lower, check;
	do {
		__asm__ volatile ("mftbu %0" : "=r" (upper));
		__asm__ volatile ("mftb %0" : "=r" (lower));
		__asm__ volatile ("mftbu %0" : "=r" (check));
	} while (upper != check);
	return ((uint64_t)upper << 32) | lower;
}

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

void mach_driver_init(const char **applep)
{
}

void mach_sq_init(const char **envp)
{
}

void psynch_inproc_init(const char **envp)
{
}

void dserver_rpc_spin_init(const char **envp)
{
}

void sigexc_setup(void)
{
}

// Mac OS X 10.5 has no vouchers
int voucher_mach_msg_adopt(void *msg)
{
	return 0;
}

void voucher_mach_msg_revert(int state)
{
}

int voucher_mach_msg_set(void *msg)
{
	return 0;
}

// The thread-specific data base is the one place where the kernel is told about the thread's data block: with no
// translation layer yet, the call is ignored (the block is found through the thread's own registers on this slice)
int __thread_set_tsd_base(void *tsd_base)
{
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

// Sleeping through the host kernel is one of the entries the translation layer provides (see darling_syscall_stubs.S)
int __darling_nanosleep(int cancelable, int64_t tv_sec, int32_t tv_nsec)
{
	return 78; // ENOSYS
}

// libplatform hands its optimised string functions to the kernel library at start up; this one keeps using the generic ones
int __libkernel_platform_init(const void *string_functions)
{
	return 0; // KERN_SUCCESS
}

// Whether the processor has AltiVec, which the GCC runtime asks when it saves and restores registers: the answer comes
// from the commpage (or sysctl hw.optional.altivec), neither of which exists yet, so no vector register is assumed
int _cpu_has_altivec = 0;

/*
 * The host call table the wrappers of the host libraries (src/native) resolve their functions through. The
 * execution layer of the ppc slice sets it when the process starts; there is no host to call before that.
 */
struct elf_calls;
struct elf_calls *_elfcalls = 0;
