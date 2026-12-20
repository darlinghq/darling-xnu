#ifndef DARLING_STAT_BIRTHTIME_H
#define DARLING_STAT_BIRTHTIME_H

#include <stddef.h>
#include <stdint.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

// Fixed Linux statx UAPI layout. Only the result mask and birth time are used;
// retain the complete 256-byte buffer for the kernel's other result fields.
LINUX_ABI_BEGIN
struct darling_birth_statx {
	uint32_t mask;
	unsigned char before_birth[76];
	int64_t birth_seconds;
	uint32_t birth_nanoseconds;
	uint32_t birth_reserved;
	unsigned char remainder[160];
};
LINUX_ABI_END
_Static_assert(sizeof(struct darling_birth_statx) == 256, "Linux statx size");
_Static_assert(offsetof(struct darling_birth_statx, birth_seconds) == 80, "Linux statx birth offset");

struct darling_birthtime {
	int64_t seconds;
	uint32_t nanoseconds;
};

// Preserve the distinction between a real epoch timestamp and unavailable data.
static inline int darling_birthtime_at(int fd, const char* path, int flags, struct darling_birthtime* birth)
{
#ifdef __NR_statx
	struct darling_birth_statx st;
	if (LINUX_SYSCALL(__NR_statx, fd, path, flags,
			0x0800 /* STATX_BTIME */, &st) == 0 && (st.mask & 0x0800)) {
		birth->seconds = st.birth_seconds;
		birth->nanoseconds = st.birth_nanoseconds;
		return 1;
	}
#else
	(void)fd;
	(void)path;
	(void)flags;
#endif
	birth->seconds = 0;
	birth->nanoseconds = 0;
	return 0;
}

#endif
