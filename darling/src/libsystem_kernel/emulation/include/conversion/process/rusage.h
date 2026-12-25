#ifndef DARLING_CONVERSION_PROCESS_RUSAGE
#define DARLING_CONVERSION_PROCESS_RUSAGE

#include <stddef.h>
#include <sys/resource.h>

// Converts in place a struct rusage that Linux has written: both systems use the same layout, but ru_maxrss is in
// kilobytes on Linux and in bytes on Darwin. `rusage` may be NULL.
static inline void rusage_linux_to_bsd(void* rusage)
{
	if (rusage == NULL)
		return;

	long* maxrss = &((struct rusage*) rusage)->ru_maxrss;
	// saturate: a 32-bit long cannot hold a resident set of 2 GiB or more in bytes
	*maxrss = *maxrss > __LONG_MAX__ / 1024 ? __LONG_MAX__ : *maxrss * 1024;
}

#endif // DARLING_CONVERSION_PROCESS_RUSAGE
