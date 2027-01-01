#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getuid.h>
#include <darling/emulation/other/mach/lkm.h>
#if defined(__aarch64__)
#include <darling/emulation/linux_premigration/elfcalls_size.h>
// The commpage layout (a private header)
#define PRIVATE 1
#include <arm/cpu_capabilities.h>
#undef PRIVATE
#elif defined(__ppc__)
// The commpage layout (a private header)
#define PRIVATE 1
#include <machine/cpu_capabilities.h>
#undef PRIVATE
#endif

#include <fcntl.h>
#include <unistd.h>
#include <sys/resource.h>
#include <_libkernel_init.h>

#include <darling/emulation/linux_premigration/signal/sigexc.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/linux_premigration/misc/ioctl.h>
#include <darling/emulation/common/guarded/table.h>
#include <darling/emulation/linux_premigration/elfcalls_wrapper.h>
#include <darling/emulation/linux_premigration/ext/sys/linux_time.h>
#include <darling/emulation/xnu_syscall/machdep/impl/tls.h>
#include <darling/emulation/xnu_syscall/mach/impl/mach_time.h>

#include <elfcalls.h>

extern int sys_open(const char*, int, int);
extern int close_internal(int);
extern int sys_write(int, const void*, int);
extern int sys_kill(int, int);
extern int sys_getrlimit(int, struct rlimit*);
extern int sys_dup2(int, int);
extern int sys_fcntl(int, int, int);

VISIBLE
struct elf_calls* _elfcalls;
#if defined(__aarch64__)
// Size of the loader's elf_calls table in bytes, 0 when the loader did not say.
size_t _elfcalls_size;
#endif

static bool use_per_thread_driver_fd = false;

extern void _xtrace_postfork_child(void);

void mach_driver_init(const char** applep)
{
#if defined(__aarch64__)
	// Both the static dyld copy and the dynamic kernel copy publish TSD. The
	// latter must initialize this offset too, including on new guest threads.
	if (applep != NULL) {
		for (int i = 0; applep[i] != NULL; ++i) {
			if (strncmp(applep[i], "darling_tsd_slot_offset=", 24) == 0) {
				const char* end = NULL;
				unsigned long offset = __simple_atoi16(applep[i] + 24, &end);
				if (end && *end == '\0' && end != applep[i] + 24)
					sys_thread_set_native_tsd_slot_offset(offset);
			} else if (strncmp(applep[i], "darling_rseq_cpu_offset=", 24) == 0) {
				const char* end = NULL;
				unsigned long offset = __simple_atoi16(applep[i] + 24, &end);
				if (end && *end == '\0' && end != applep[i] + 24)
					sys_thread_set_rseq_cpu_id_offset(offset);
			}
		}
	}
#endif

	// mldr supplies the interface in the Apple vector for both initializers.
	// Apple libSystem does not register Darling's dyld callbacks.
	if (applep != NULL)
	{
		int i;
		for (i = 0; applep[i] != NULL; i++)
		{
			if (strncmp(applep[i], "elf_calls=", 10) == 0)
			{
				uintptr_t table = (uintptr_t) __simple_atoi16(applep[i] + 10, NULL);
				_elfcalls = (struct elf_calls*) table;
#if defined(__aarch64__)
				_elfcalls_size = elfcalls_size_from_apple(applep);
#endif
			}
		}
	}
#ifndef VARIANT_DYLD
	// Retain the registered loader callback for native Darling libSystem.
	void* (*p2)(void) = NULL;
	if (!_elfcalls && _darling_libkernel_functions && _darling_libkernel_functions->dyld_func_lookup) {
		_darling_libkernel_functions->dyld_func_lookup("__dyld_get_elfcalls", (void**)&p2);
		if (p2) {
			_elfcalls = p2();
#if defined(__aarch64__)
			size_t (*get_size)(void) = NULL;
			_elfcalls_size = 0;
			_darling_libkernel_functions->dyld_func_lookup("__dyld_get_elfcalls_size", (void**)&get_size);
			if (_elfcalls && get_size)
				_elfcalls_size = get_size();
#endif
		}
	}

#if defined(__aarch64__)
	if (applep) {
		// dyld links its own static copy of the TSD table (tls.c) and registered the main thread's
		// TSD base (its main pthread structure) only there. Register the same base in this library's
		// table; otherwise the main thread falls back to the shared zero TSD page, and libpthread
		// adopts a pthread structure with thread_id 0 (breaking mutex ownership checks).
		void* (*dyld_get_tsd_base)(void) = NULL;
		if (_darling_libkernel_functions && _darling_libkernel_functions->dyld_func_lookup)
			_darling_libkernel_functions->dyld_func_lookup("__dyld_get_tsd_base", (void**)&dyld_get_tsd_base);
		if (dyld_get_tsd_base && !sys_thread_has_tsd_base()) {
			void* base = dyld_get_tsd_base();
			if (base != NULL)
				sys_thread_set_tsd_base(base, 0);
		}
	}
#endif

	if (applep) {
		// this is not a fork; guard the main thread's RPC FD we get from mldr
		// (in the child after a fork, sys_fork already takes care of this)
		guard_entry_options_t options;
		options.close = _elfcalls ? _elfcalls->dserver_close_socket : NULL;
		guard_table_add(__dserver_per_thread_socket(), guard_flag_prevent_close | guard_flag_close_on_fork, &options);
		int lifetime_pipe = __dserver_get_process_lifetime_pipe();
		if (lifetime_pipe != -1) {
			options.close = _elfcalls ? _elfcalls->dserver_close_process_lifetime_pipe : NULL;
			guard_table_add(lifetime_pipe, guard_flag_prevent_close | guard_flag_close_on_fork, &options);
		}
	}
#endif

	// after an exec; dyld gets here before it loads anything for the program
	if (applep) {
		__apply_inherited_guest_uid();
	}

	// mach_driver_init() gets called at several points in application's lifetime:
	// 1) When dyld loads
	// 2) When libc initializes
	// 3) After forking

	// this was previously done when the LKM was in-use.
	// now with per-thread dserver FDs, this is more complicated to do.
	// TODO: find a suitable way of doing this.
#if 0
#ifdef VARIANT_DYLD
	struct rlimit lim;
	if (sys_getrlimit(RLIMIT_NOFILE, &lim) == 0 && driver_fd != lim.rlim_cur)
	{
		// sys_getrlimit intentionally reports a limit lower by 1
		// so that our fd remains "hidden" to applications.
		// It also means rlim_cur is not above the limit
		// in the following statement.
		int d = sys_dup2(driver_fd, lim.rlim_cur);
		close_internal(driver_fd);

		driver_fd = d;
	}
#endif
#endif

	if (!applep) {
		// we're being called in the child after a fork; let xtrace know about it
		_xtrace_postfork_child();
	}

	// look up the vDSO clock now, while the host's dynamic loader can be used safely;
	// the vDSO stays mapped at the same address in a forked child
	__darling_vdso_clock_init();
}

__attribute__((visibility("default")))
int lkm_call(int call_nr, void* arg)
{
	__simple_printf("Something called the old LKM API (nr = %d)\n", call_nr);
	__builtin_unreachable();
}

__attribute__((visibility("default")))
int lkm_call_raw(int call_nr, void* arg)
{
	__simple_printf("Something called the old LKM API (nr = %d)\n", call_nr);
	__builtin_unreachable();
}

VISIBLE
int mach_driver_get_fd(void) {
	return __dserver_per_thread_socket();
};

VISIBLE
void* elfcalls_get_pointer(void) {
	return _elfcalls;
};

#if defined(__aarch64__)
VISIBLE
size_t elfcalls_get_size(void) {
	return _elfcalls ? _elfcalls_size : 0;
}
#endif

uint64_t darling_monotonic_ns(void)
{
	struct timespec ts;
	uint64_t out;
	
	clock_gettime(CLOCK_MONOTONIC, &ts);
	
	out = ts.tv_nsec;
	out += ts.tv_sec * NSEC_PER_SEC;
	
	return out;
}

#if defined(__aarch64__)
// The commpage's USER_TIMEBASE says whether user space may read the timebase counter itself. Then
// mach_absolute_time() is CNTVCT_EL0 plus the commpage's TIMEBASE_OFFSET, which is read on both sides
// of the counter so that an offset changed meanwhile is noticed (Darwin's arm64 commpage layout).
// mldr sets it for the translator, whose counter runs at the timebase's 24 MHz on CLOCK_MONOTONIC.
// A native host leaves it clear: its counter has another rate and origin.
static inline bool user_timebase(uint64_t* now)
{
	if (*(volatile uint8_t*)_COMM_PAGE_USER_TIMEBASE == USER_TIMEBASE_NONE)
		return false;

	volatile uint64_t* offset = (volatile uint64_t*)_COMM_PAGE_TIMEBASE_OFFSET;
	uint64_t before, count;

	// keeps the counter read from moving before earlier instructions
	__builtin_arm_isb(15);
	do {
		before = *offset;
		count = __builtin_arm_rsr64("CNTVCT_EL0");
	} while (before != *offset);

	*now = count + before;
	return true;
}
#endif

#if defined(__ppc__)
// A PowerPC Mac's mach_absolute_time() is its time base. mldr's commpage gives the length of a tick (TIMEBASE_NS,
// version 4 and later), and its time base runs on CLOCK_MONOTONIC in ticks of that length, the unit of
// DARLING_MACH_TIMEBASE_NUMER/DENOM. An older mldr has no such field: then the time comes from the system call.
static inline bool user_timebase(uint64_t* now)
{
	if (*(volatile uint16_t*)_COMM_PAGE_VERSION < 4
		|| *(volatile uint32_t*)_COMM_PAGE_TIMEBASE_NS != DARLING_MACH_TIMEBASE_NUMER / DARLING_MACH_TIMEBASE_DENOM)
		return false;

	uint32_t upper, lower, again;
	// the upper half again: a carry out of the lower half between the two reads is noticed
	do {
		__asm__ volatile("mftbu %0" : "=r"(upper));
		__asm__ volatile("mftb %0" : "=r"(lower));
		__asm__ volatile("mftbu %0" : "=r"(again));
	} while (upper != again);

	*now = ((uint64_t)upper << 32) | lower;
	return true;
}
#endif

// Out of line, so that the counter path of mach_absolute_time() needs no stack frame
static __attribute__((noinline)) uint64_t monotonic_mach_time(void)
{
	return darling_ns_to_mach(darling_monotonic_ns());
}

VISIBLE
uint64_t mach_absolute_time(void)
{
#if defined(__aarch64__) || defined(__ppc__)
	uint64_t now;
	if (user_timebase(&now))
		return now;
#endif
	return monotonic_mach_time();
}
