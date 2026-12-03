// SYS_thread_selfcounts (186): the performance counters of the calling thread.
//
// QUIRK: the call is not documented. It answers the way a Mac without counters available to the caller does: types 1
// to 3 succeed and write zeros (at most 16 bytes, the {instructions, cycles} pair), a null buffer is EFAULT and any
// other type is ENOTSUP. Linux's perf counters are not used: they are not usually open to a process and have no
// equivalent of the call's types. Evidence: black-box observation on macOS 26.7.3 x86_64 (tier 2).
// Test: darling/tests/thread-selfcounts.c
#include <darling/emulation/xnu_syscall/bsd/impl/misc/thread_selfcounts.h>

#include <sys/errno.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

long sys_thread_selfcounts(int type, void* buf, unsigned long nbytes)
{
	uint64_t counts[2] = { 0, 0 };
	unsigned long n;

	if (type < 1 || type > 3)
		return -ENOTSUP;
	if (nbytes == 0)
		return 0;
	if (!buf)
		return -EFAULT;

	n = nbytes < sizeof(counts) ? nbytes : sizeof(counts);
	memcpy(buf, counts, n);
	return 0;
}
