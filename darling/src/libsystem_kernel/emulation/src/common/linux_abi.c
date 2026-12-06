// Copyright (C) 2026 Lubos Dolezel
#include <darling/emulation/common/base.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN

#define LINUX_EINTR 4

#define LINUX_FUTEX_OP_MASK 0x7f // without FUTEX_PRIVATE_FLAG and FUTEX_CLOCK_REALTIME
#define LINUX_FUTEX_WAIT 0
#define LINUX_FUTEX_CMP_REQUEUE 4
#define LINUX_FUTEX_WAIT_BITSET 9

#define LINUX_TIMER_ABSTIME 1

// What the kernel reads, copied in its byte order
struct scratch
{
	unsigned int timespec[2];
	unsigned long long sigset;
};

// A struct timespec of the guest (two longs, as in the i386 kernel's 32-bit timespec): copied to the scratch
// area for the kernel to read
static long timespec_in(long ts, struct scratch* scratch)
{
	if (ts == 0)
		return 0;
	const long* words = (const long*) ts;
	scratch->timespec[0] = linux_le32(words[0]);
	scratch->timespec[1] = linux_le32(words[1]);
	return (long) scratch->timespec;
}

static void words_out(long p, unsigned long n)
{
	if (p != 0)
		linux_le32_array((void*) p, n);
}

static void convert_args(int nr, long* a1, long* a2, long* a3, long* a4, long* a6, struct scratch* scratch)
{
	switch (nr)
	{
		case __NR_futex:
			// The calls that wait compare the futex word with a value: the word is in the guest's byte order, so the
			// value is given in the order the host reads the word in
			switch (*a2 & LINUX_FUTEX_OP_MASK)
			{
				case LINUX_FUTEX_WAIT:
				case LINUX_FUTEX_WAIT_BITSET:
					*a3 = linux_le32(*a3);
					*a4 = timespec_in(*a4, scratch);
					break;
				case LINUX_FUTEX_CMP_REQUEUE:
					*a6 = linux_le32(*a6);
					break;
			}
			break;
		case __NR_nanosleep:
			*a1 = timespec_in(*a1, scratch);
			break;
		case __NR_clock_nanosleep:
			*a3 = timespec_in(*a3, scratch);
			break;
		case __NR_rt_sigprocmask:
			if (*a2 != 0 && *a4 == sizeof(unsigned long long))
			{
				scratch->sigset = linux_le64(*(const unsigned long long*) *a2);
				*a2 = (long) &scratch->sigset;
			}
			break;
	}
}

static void convert_results(int nr, long ret, long a1, long a2, long a3, long a4)
{
	switch (nr)
	{
		case __NR_clock_gettime:
		case __NR_clock_getres:
			if (ret == 0)
				words_out(a2, 2);
			break;
		case __NR_nanosleep:
			if (ret == -LINUX_EINTR)
				words_out(a2, 2);
			break;
		case __NR_clock_nanosleep:
			if (ret == -LINUX_EINTR && !(a2 & LINUX_TIMER_ABSTIME))
				words_out(a4, 2);
			break;
		case __NR_pipe:
		case __NR_pipe2:
			if (ret == 0)
				words_out(a1, 2);
			break;
		case __NR_wait4:
			// the status of the child that was waited for
			if (ret > 0)
				words_out(a2, 1);
			break;
		case __NR_rt_sigprocmask:
			if (ret == 0 && a3 != 0 && a4 == sizeof(unsigned long long))
				*(unsigned long long*) a3 = linux_le64(*(unsigned long long*) a3);
			break;
	}
}

long linux_abi_call(linux_abi_syscall_fn fn, long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	struct scratch scratch;
	const long out1 = a1, out2 = a2, out3 = a3, out4 = a4;

	convert_args(nr, &a1, &a2, &a3, &a4, &a6, &scratch);
	long ret = fn(a1, a2, a3, a4, a5, a6, nr);
	convert_results(nr, ret, out1, out2, out3, out4);
	return ret;
}

long linux_syscall(long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	return linux_abi_call(linux_syscall_direct, a1, a2, a3, a4, a5, a6, nr);
}

#endif
