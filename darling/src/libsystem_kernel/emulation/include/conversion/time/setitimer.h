#ifndef DARLING_CONVERSION_TIME_SETITIMER
#define DARLING_CONVERSION_TIME_SETITIMER


#include <darling/emulation/common/linux_abi.h>

#include <darling/emulation/conversion/time/gettimeofday.h>

struct bsd_itimerval
{
	struct bsd_timeval it_interval;
	struct bsd_timeval it_value;
};

LINUX_ABI_BEGIN
struct linux_itimerval
{
	struct linux_timeval it_interval;
	struct linux_timeval it_value;
};
LINUX_ABI_END

#endif // DARLING_CONVERSION_TIME_SETITIMER
