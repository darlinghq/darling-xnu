#include <darling/emulation/xnu_syscall/bsd/impl/mman/madvise.h>

#include <sys/errno.h>

#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/common/string.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/sysctl_proc.h>

#include <stddef.h>

#define MADV_DONTNEED 4
#define MADV_FREE 5
#define MADV_ZERO_WIRED_PAGES 6
#define MADV_FREE_REUSABLE 7
#define MADV_FREE_REUSE 8
#define MADV_CAN_REUSE 9
#define MADV_PAGEOUT 10
#define MADV_ZERO 11

#define LINUX_MADV_FREE 8
#define LINUX_MADV_COLD 20
#define LINUX_MADV_POPULATE_WRITE 23

// MADV_POPULATE_WRITE needs Linux 5.14. Probe once with an empty range:
// Linux validates the advice before it returns 0 for len == 0.
static int populate_write_supported(void)
{
	static int supported = -1;

	if (supported < 0)
		supported = LINUX_SYSCALL(__NR_madvise, 0, 0, LINUX_MADV_POPULATE_WRITE) == 0;
	return supported;
}

// Linux splits a transparent huge page when MADV_FREE covers only part of it,
// and libmalloc gives the free hints for single 4 KiB pages of regions that
// would otherwise stay backed by huge pages. When the host backs all anonymous
// memory with huge pages ("always"), only whole huge pages in the range are
// freed, which keeps the others intact; the hint is advisory, so freeing less
// than the range is within the contract. With "madvise" or "never" this layer
// never gets huge pages (it doesn't ask for them), and the range is passed on whole.
//
// The policy is read once per process; 0 means "pass the range on whole".
static unsigned long free_granule = (unsigned long) -1;

static unsigned long huge_page_free_granule(void)
{
	unsigned long granule = __atomic_load_n(&free_granule, __ATOMIC_RELAXED);
	char buffer[64];
	const char* selected;

	if (granule != (unsigned long) -1)
		return granule;

	granule = 0;
	if (read_string("/Volumes/SystemRoot/sys/kernel/mm/transparent_hugepage/enabled", buffer, sizeof(buffer)))
	{
		// the active policy is the one in brackets
		for (selected = buffer; *selected != '\0' && *selected != '['; ++selected)
			;
		if (strncmp(selected, "[always]", 8) == 0)
		{
			granule = 2 * 1024 * 1024;
			if (read_string("/Volumes/SystemRoot/sys/kernel/mm/transparent_hugepage/hpage_pmd_size", buffer, sizeof(buffer)))
			{
				unsigned long size = __simple_atoi(buffer, NULL);
				if (size >= 4096 && (size & (size - 1)) == 0)
					granule = size;
			}
		}
	}

	__atomic_store_n(&free_granule, granule, __ATOMIC_RELAXED);
	return granule;
}

// Whether all of [start, start + len) is mapped. A hint that passes less than the
// range on to Linux has to check the rest itself.
static int range_mapped(unsigned long start, unsigned long len)
{
	unsigned char residency[512];

	while (len > 0)
	{
		unsigned long chunk = sizeof(residency) * 4096;

		if (chunk > len)
			chunk = len;
		// any other error says nothing about the mapping
		int ret = LINUX_SYSCALL(__NR_mincore, start, chunk, residency);
		if (ret < 0)
			return ret != -LINUX_ENOMEM;
		start += chunk;
		len -= chunk;
	}

	return 1;
}

// madvise() on macOS takes any address and length: the range is widened to
// whole pages (the start rounded down, the end rounded up) instead of being
// rejected as Linux does for an unaligned start. Returns 0 for a range that does
// not fit into the address space.
static int round_to_pages(void** addr, unsigned long* len)
{
	unsigned long start = (unsigned long) *addr;
	unsigned long end = start + *len;
	unsigned long rounded_end = (end + 4095) & ~4095UL;

	if (end < start || rounded_end < end)
		return 0;

	start &= ~4095UL;
	*addr = (void*) start;
	*len = rounded_end - start;
	return 1;
}

// QUIRK: a range that is not entirely mapped fails with EINVAL, where Linux
// reports ENOMEM; only one that starts in the first page or above the user
// addresses fails with ENOMEM. Evidence: black-box observation on
// macOS 26.7.3 x86_64 (tier 2), for the advice values 0 to 9 and private, shared,
// read-only and file memory.
// Test: test_quirk_madvise_unmapped_einval (madvise_rounding.c)
static int unmapped_error(void* addr)
{
	unsigned long long start = (unsigned long) addr;

	return start < 4096 || start >> 47 != 0 ? -ENOMEM : -EINVAL;
}

static int madvise_error(void* addr, int ret)
{
	return ret == -LINUX_ENOMEM ? unmapped_error(addr) : errno_linux_to_bsd(ret);
}

// The result of a hint that Linux can't or needn't apply: only a hole is an error.
static int ignored_hint(void* addr, unsigned long len)
{
	return range_mapped((unsigned long) addr, len) ? 0 : unmapped_error(addr);
}

long sys_madvise(void* addr, unsigned long len, int advice)
{
	int ret;

	// XNU's MADV_ZERO (macOS 15) zero-fills the range, or fails with ENOTSUP where it can't, and callers then
	// zero the range themselves. Returning success without zeroing would leave stale data in memory the caller
	// treats as zeroed.
	if (advice == MADV_ZERO)
		return -ENOTSUP;

	// Observed on macOS 26.7.3, like the errors above.
	if (advice == MADV_PAGEOUT)
		return -ENOTSUP;
	if (advice < 0 || advice > MADV_ZERO)
		return -EINVAL;
	if (len == 0)
		return 0;

	// Observed on macOS 26 (x86_64; see madvise_rounding.c): an
	// unaligned address succeeds for the reuse, reusable, free and
	// willneed hints.
	if (!round_to_pages(&addr, &len))
		return -EINVAL;

	if (advice == MADV_FREE_REUSE)
	{
		// XNU keeps reused pages from being discarded from now on. Under
		// Linux MADV_FREE only a write does that; a write prefault cancels
		// the lazy free without changing what the pages contain.
		if (populate_write_supported() && LINUX_SYSCALL(__NR_madvise, addr, len, LINUX_MADV_POPULATE_WRITE) == 0)
			return 0;
		// XNU's reuse does not fault pages in, so it succeeds where
		// populating cannot (read-only or special mappings).
		return ignored_hint(addr, len);
	}

	if (advice == MADV_FREE || advice == MADV_FREE_REUSABLE)
	{
		// Without a way to undo it on MADV_FREE_REUSE, a lazily freed page
		// could still be zeroed after the caller reused it; keep the hint
		// a no-op then.
		if (advice == MADV_FREE_REUSABLE && !populate_write_supported())
			return ignored_hint(addr, len);

		unsigned long granule = huge_page_free_granule();
		if (granule != 0)
		{
			// only the whole huge pages in the range
			unsigned long first = (unsigned long) addr;
			unsigned long last = first + len;
			unsigned long start = (first + granule - 1) & ~(granule - 1);
			unsigned long end = last & ~(granule - 1);

			if (end <= start)
				start = end = last;

			// the parts that are left out still have to be mapped
			if (!range_mapped(first, start - first) || !range_mapped(end, last - end))
				ret = -LINUX_ENOMEM;
			else
				ret = 0;

			if (end > start)
			{
				int freed = LINUX_SYSCALL(__NR_madvise, start, end - start, LINUX_MADV_FREE);
				if (freed < 0)
					ret = freed;
			}
		}
		else
		{
			ret = LINUX_SYSCALL(__NR_madvise, addr, len, LINUX_MADV_FREE);
		}

		// Linux only lazily frees private anonymous memory (and only since
		// 4.5); the hint is advisory, so other mappings succeed as before.
		// Linux can report such a mapping before it gets to a hole.
		if (ret == -LINUX_EINVAL)
			return ignored_hint(addr, len);
		if (ret < 0)
			ret = madvise_error(addr, ret);
		return ret;
	}

	if (advice == MADV_ZERO_WIRED_PAGES || advice == MADV_CAN_REUSE)
		return ignored_hint(addr, len);

	if (advice == MADV_DONTNEED)
	{
		// madvise(2) on macOS: a statement about expected access; only
		// MADV_FREE gives up the contents. Linux's MADV_DONTNEED discards
		// them, MADV_COLD does not.
		ret = LINUX_SYSCALL(__NR_madvise, addr, len, LINUX_MADV_COLD);
		// EINVAL (locked pages, or Linux before 5.4): the hint is not taken
		if (ret == -LINUX_EINVAL)
			return ignored_hint(addr, len);
		if (ret < 0)
			ret = madvise_error(addr, ret);
		return ret;
	}

	// 0 to 3 are the same on Linux
	ret = LINUX_SYSCALL(__NR_madvise, addr, len, advice);

	if (ret < 0)
		ret = madvise_error(addr, ret);

	return ret;
}
