// SYS_thread_selfcounts (186). Some user processes poll this in a tight loop;
// returning -ENOSYS causes a hot spin in those consumers. Type 1 writes
// {instructions, cycles}; approximate both with CLOCK_MONOTONIC nanoseconds so
// successive samples are strictly monotonic (callers expect growth).
#include <darling/emulation/xnu_syscall/bsd/impl/misc/thread_selfcounts.h>

#include <sys/errno.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct linux_timespec {
	long tv_sec;
	long tv_nsec;
};

long sys_thread_selfcounts(int type, void* buf, unsigned long nbytes)
{
	uint64_t counts[2];
	struct linux_timespec ts;
	uint64_t t;
	unsigned long n;
	long rv;

	if (type != 1)
		return -EINVAL;
	if (!buf || nbytes == 0)
		return -EFAULT;

	/* CLOCK_MONOTONIC == 1. */
	rv = LINUX_SYSCALL(__NR_clock_gettime, 1, &ts);
	if (rv < 0)
		return -EINVAL;

	t = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
	counts[0] = t; /* instructions (monotonic stand-in) */
	counts[1] = t; /* cycles */

	n = nbytes < sizeof(counts) ? nbytes : sizeof(counts);
	memcpy(buf, counts, n);
	return 0;
}
