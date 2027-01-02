#include <darling/emulation/xnu_syscall/bsd/impl/psynch/ulock_wait.h>

#include <sys/errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

#include <darling/emulation/xnu_syscall/bsd/impl/bsdthread/pthread_canceled.h>
#include <darling/emulation/xnu_syscall/mach/impl/mach_time.h>

struct timespec
{
	long tv_sec;
	long tv_nsec;
};

// futex_waitv(2) always uses 64-bit time and pointer fields, also for 32-bit callers.
struct waitv_timespec
{
	int64_t tv_sec;
	int64_t tv_nsec;
};

struct futex_waitv_entry
{
	uint64_t val;
	uint64_t uaddr;
	uint32_t flags;
	uint32_t reserved;
};

#ifndef __NR_futex_waitv
#	define __NR_futex_waitv 449
#endif
#define WAITV_FUTEX_32 2
#define MONOTONIC_CLOCK 1

// A wait on a 64-bit word.
//
// A futex compares only 32 bits, so waiting on the low half alone would sleep through a change
// of the high half (and miss its wake-up if the change happens between a separate 64-bit check and
// the futex call). futex_waitv() queues the thread on both halves of the word and compares both
// under the futex hash bucket locks, so the 64-bit comparison and the decision to sleep are one
// atomic step. A wake on the address of the word (its low half) reaches the thread.
// The timeout of futex_waitv() is absolute.
static long ulock_wait64(void* addr, uint64_t value, uint64_t timeout_ns, uint32_t futex_flags, bool cancel_point)
{
	struct futex_waitv_entry words[2];
	struct waitv_timespec abs_timeout;
	struct waitv_timespec* timeout = NULL;

	words[0].val = (uint32_t) value;
	words[0].uaddr = (uint64_t)(uintptr_t) addr;
	words[0].flags = WAITV_FUTEX_32 | futex_flags;
	words[0].reserved = 0;
	words[1].val = (uint32_t) (value >> 32);
	words[1].uaddr = (uint64_t)(uintptr_t) addr + 4;
	words[1].flags = WAITV_FUTEX_32 | futex_flags;
	words[1].reserved = 0;

	if (timeout_ns != 0)
	{
		struct timespec now;
		int64_t ns;

		LINUX_SYSCALL(__NR_clock_gettime, MONOTONIC_CLOCK, &now);
		ns = (int64_t) now.tv_nsec + (int64_t) (timeout_ns % 1000000000ULL);
		abs_timeout.tv_sec = (int64_t) now.tv_sec + (int64_t) (timeout_ns / 1000000000ULL) + ns / 1000000000;
		abs_timeout.tv_nsec = ns % 1000000000;
		timeout = &abs_timeout;
	}

	if (cancel_point)
		return pthread_cancelable_syscall((long) words, 2, 0, (long) timeout, MONOTONIC_CLOCK, 0, __NR_futex_waitv);
	return LINUX_SYSCALL(__NR_futex_waitv, words, 2, 0, timeout, MONOTONIC_CLOCK);
}

// The threads of this process that are waiting on each address of a process-private operation.
//
// ulock_wait() reports how many other threads still wait on the address after it returns; callers
// of ULF_NO_ERRNO that wait for a single wake-up (pthread_dependency_wait_np) accept only 0 for
// their own completed wait, while lock slow paths treat a positive value as "keep the waiters flag
// set". A futex wait does not return that number, so it is counted here. Waits on shared memory
// can have waiters in other processes, which this table cannot see: the kernel is asked for those
// (ulock_shared_waiters()).
#define ULOCK_WAITER_BUCKETS 64
#define ULOCK_WAITER_ENTRIES 8
#define ULOCK_WAITER_UNTRACKED (-1)

struct ulock_waiter_entry
{
	uintptr_t addr;
	uint32_t count;
};

struct ulock_waiter_bucket
{
	int lock;
	struct ulock_waiter_entry entries[ULOCK_WAITER_ENTRIES];
};

static struct ulock_waiter_bucket ulock_waiter_table[ULOCK_WAITER_BUCKETS];

static struct ulock_waiter_bucket* ulock_waiter_bucket_of(void* addr)
{
	uintptr_t key = (uintptr_t) addr;
	return &ulock_waiter_table[((key >> 2) ^ (key >> 8)) % ULOCK_WAITER_BUCKETS];
}

static void ulock_waiter_lock(struct ulock_waiter_bucket* bucket)
{
	// the critical sections are a few instructions long
	while (__atomic_exchange_n(&bucket->lock, 1, __ATOMIC_ACQUIRE))
		LINUX_SYSCALL(__NR_sched_yield);
}

static void ulock_waiter_unlock(struct ulock_waiter_bucket* bucket)
{
	__atomic_store_n(&bucket->lock, 0, __ATOMIC_RELEASE);
}

// Registers the calling thread as a waiter on `addr`. Returns the index of the entry, or
// ULOCK_WAITER_UNTRACKED when the bucket has no room (the wait then reports waiters conservatively).
static int ulock_waiter_enter(void* addr)
{
	struct ulock_waiter_bucket* bucket = ulock_waiter_bucket_of(addr);
	int free_entry = ULOCK_WAITER_UNTRACKED;

	ulock_waiter_lock(bucket);
	for (int i = 0; i < ULOCK_WAITER_ENTRIES; ++i)
	{
		if (bucket->entries[i].count != 0 && bucket->entries[i].addr == (uintptr_t) addr)
		{
			++bucket->entries[i].count;
			ulock_waiter_unlock(bucket);
			return i;
		}
		if (bucket->entries[i].count == 0 && free_entry == ULOCK_WAITER_UNTRACKED)
			free_entry = i;
	}
	if (free_entry != ULOCK_WAITER_UNTRACKED)
	{
		bucket->entries[free_entry].addr = (uintptr_t) addr;
		bucket->entries[free_entry].count = 1;
	}
	ulock_waiter_unlock(bucket);
	return free_entry;
}

// Removes the calling thread from the waiters of `addr` and returns how many others still wait.
static int ulock_waiter_leave(void* addr, int entry)
{
	struct ulock_waiter_bucket* bucket = ulock_waiter_bucket_of(addr);
	int others;

	if (entry == ULOCK_WAITER_UNTRACKED)
		return 1;
	ulock_waiter_lock(bucket);
	others = (int) --bucket->entries[entry].count;
	ulock_waiter_unlock(bucket);
	return others;
}

// The threads of any process that wait on an address of shared memory. Requeueing the waiters of
// a futex onto the address they already wait on neither wakes nor moves them, and the call returns
// how many it went through. It reads nothing from the address. When it fails (the memory was
// unmapped after the wake-up), report that someone may be waiting.
static int ulock_shared_waiters(void* addr)
{
	long count = LINUX_SYSCALL(__NR_futex, addr, FUTEX_REQUEUE, 0, INT_MAX, addr);
	return count >= 0 ? (int) count : 1;
}

// timeout_ns is in ns
long sys_ulock_wait2(uint32_t operation, void* addr, uint64_t value, uint64_t timeout_ns, uint64_t value2)
{
	int ret, op;
	struct timespec ts;

	(void)value2;

	// ULF_DEADLINE: the timeout is an absolute deadline in mach_absolute_time units, not a
	// delta in nanoseconds. Convert it once here, so that everything below (and the futex
	// timeout) stays relative. A deadline that has already passed is reduced to the shortest
	// wait rather than reported as a timeout straight away: the value comparison still has to
	// happen, and futex(FUTEX_WAIT) makes it atomically with the decision to sleep.
	if ((operation & XNU_ULF_DEADLINE) && timeout_ns != 0)
	{
		uint64_t now_ns = darling_monotonic_ns();
		uint64_t deadline_ns = darling_mach_to_ns(timeout_ns);

		timeout_ns = (deadline_ns > now_ns) ? (deadline_ns - now_ns) : 1;
	}

	if (timeout_ns > 0)
	{
		ts.tv_sec = timeout_ns / 1000000000ULL;
		ts.tv_nsec = timeout_ns % 1000000000ULL;
	}

	op = operation & XNU_UL_OPCODE_MASK;
	if (op == XNU_UL_COMPARE_AND_WAIT || op == XNU_UL_UNFAIR_LOCK ||
		op == XNU_UL_COMPARE_AND_WAIT_SHARED || op == XNU_UL_UNFAIR_LOCK64_SHARED ||
		op == XNU_UL_COMPARE_AND_WAIT64 || op == XNU_UL_COMPARE_AND_WAIT64_SHARED)
	{
		uintptr_t align_mask = xnu_ulock_op_is_64bit(op) ? 7 : 3;
		if (addr == NULL || ((uintptr_t) addr & align_mask) != 0)
			return -EINVAL;

		struct timespec* timeout = (timeout_ns != 0) ? &ts : NULL;
		// operations on memory shared between processes must use the shared futex key
		uint32_t futex_flags = xnu_ulock_op_is_shared(op) ? 0 : FUTEX_PRIVATE_FLAG;
		bool cancel_point = (operation & XNU_ULF_WAIT_CANCEL_POINT) != 0;
		bool counted = !xnu_ulock_op_is_shared(op);
		int waiter_entry = counted ? ulock_waiter_enter(addr) : ULOCK_WAITER_UNTRACKED;

		ret = -LINUX_ENOSYS;
		if (xnu_ulock_op_is_64bit(op))
			ret = ulock_wait64(addr, value, timeout_ns, futex_flags, cancel_point);

		if (ret == -LINUX_ENOSYS)
		{
			// (Also the fallback of 64-bit waits on hosts older than Linux 5.16, which lack
			// futex_waitv: they wait on the low half only, after checking the high half.)
			if (xnu_ulock_op_is_64bit(op) && *(volatile uint32_t*) ((char*) addr + 4) != (uint32_t) (value >> 32))
				return counted ? ulock_waiter_leave(addr, waiter_entry) : ulock_shared_waiters(addr);

			// like xnu's ulock_wait, a cancellation point wait acts on a pending cancel first,
			// and is interrupted (with EINTR) when the thread is marked for cancellation while it waits
			if (cancel_point)
				ret = pthread_cancelable_syscall((long) addr, FUTEX_WAIT | futex_flags,
					(long) value, (long) timeout, 0, 0, __NR_futex);
			else
				ret = LINUX_SYSCALL(__NR_futex, addr, FUTEX_WAIT | futex_flags,
					value, timeout);
		}

		// Unlike ulock_wait(), futex(FUTEX_WAIT) does not return how many other threads are
		// now (still) waiting on the address, so the waiters of this process are counted
		// (see ulock_waiter_enter()), except on shared memory, where the kernel counts them.
		int others = counted ? ulock_waiter_leave(addr, waiter_entry) : 0;
		if (ret >= 0 || ret == -LINUX_EAGAIN)
			ret = counted ? others : ulock_shared_waiters(addr);
	}
	else
		return -EINVAL;

	// Returned verbatim to ULF_NO_ERRNO callers, which switch on the exact -errno.
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);

	return ret;
}

// timeout is in us
long sys_ulock_wait(uint32_t operation, void* addr, uint64_t value, uint32_t timeout)
{
	uint64_t timeout_ns = (uint64_t)timeout * 1000ULL;
	return sys_ulock_wait2(operation, addr, value, timeout_ns, 0);
}
