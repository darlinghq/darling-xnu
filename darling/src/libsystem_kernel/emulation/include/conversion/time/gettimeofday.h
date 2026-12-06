#ifndef DARLING_CONVERSION_TIME_GETTIMEOFDAY
#define DARLING_CONVERSION_TIME_GETTIMEOFDAY


#include <darling/emulation/common/linux_abi.h>

#include <stdint.h>

struct bsd_timeval
{
	unsigned long tv_sec;
	int32_t tv_usec;
};

LINUX_ABI_BEGIN
struct linux_timeval
{
	unsigned long tv_sec;
	long tv_usec;
};
LINUX_ABI_END

#endif // DARLING_CONVERSION_TIME_GETTIMEOFDAY
