// BSDTHREAD_CTL_QOS_MAX_PARALLELISM must know the cluster flag: libpthread 539
// traps unless the answer is a count or ENOTSUP.
// Build in the guest: clang qos-parallelism-cluster.c -o qos-parallelism-cluster
#include <errno.h>
#include <stdio.h>
#include <unistd.h>

#define SYS_bsdthread_ctl 478
#define QOS_MAX_PARALLELISM 0x800
#define COUNT_LOGICAL 0x1
#define CLUSTER_SHARED_RSRC 0x4
#define UNKNOWN_FLAG 0x100
#define THREAD_QOS_LEGACY 4

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static int query(unsigned long flags)
{
	errno = 0;
	return syscall(SYS_bsdthread_ctl, QOS_MAX_PARALLELISM, THREAD_QOS_LEGACY, flags, 0);
}

int main(void)
{
	int failed = 0;
	int count = query(COUNT_LOGICAL);
	if (count < 1) { printf("FAIL logical: %d errno %d\n", count, errno); failed = 1; }
	count = query(CLUSTER_SHARED_RSRC);
	if (count < 1 && errno != ENOTSUP) { printf("FAIL cluster: %d errno %d\n", count, errno); failed = 1; }
	count = query(UNKNOWN_FLAG);
	if (count != -1 || errno != EINVAL) { printf("FAIL unknown flag: %d errno %d\n", count, errno); failed = 1; }
	puts(failed ? "FAIL" : "PASS");
	return failed;
}
