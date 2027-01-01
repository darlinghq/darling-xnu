#define PRIVATE 1
#define __PTHREAD_EXPOSE_INTERNALS__

#include <darling/emulation/xnu_syscall/bsd/impl/bsdthread/bsdthread_ctl.h>
#include <darling/emulation/linux_premigration/resources/dserver-rpc-ring.h>
#include <darling/emulation/common/tsd.h>

#include <mach/kern_return.h>
#include <mach/thread_policy.h>
#include <pthread/qos_private.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/errno.h>

#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/xnu_syscall/bsd/impl/misc/sysctl.h>
#include <darlingserver/rpc.h>

#include <pthread/bsdthread_private.h>
#include <pthread/priority_private.h>

static long set_self_voucher(mach_port_name_t voucher)
{
	int status = dserver_rpc_thread_set_voucher(voucher);
	if (status < 0)
		return errno_linux_to_bsd(status);
	return status == KERN_SUCCESS ? 0 : -ENOENT;
}

static long set_self_qos(pthread_priority_t priority)
{
	int status = dserver_rpc_thread_set_requested_qos(_pthread_priority_thread_qos(priority),
			_pthread_priority_relpri(priority));
	if (status < 0)
		return errno_linux_to_bsd(status);
	if (status == KERN_TERMINATED)
		return -ESRCH;
	return status == KERN_SUCCESS ? 0 : -EINVAL;
}

static long qos_max_parallelism(thread_qos_t qos, uintptr_t flags)
{
	const uintptr_t valid_flags = _PTHREAD_QOS_PARALLELISM_COUNT_LOGICAL |
		_PTHREAD_QOS_PARALLELISM_REALTIME | _PTHREAD_QOS_PARALLELISM_CLUSTER_SHARED_RSRC;
	if (flags & ~valid_flags)
		return -EINVAL;

	// CPU clusters are not exposed. libpthread traps on any other error here.
	if (flags & _PTHREAD_QOS_PARALLELISM_CLUSTER_SHARED_RSRC)
		return -ENOTSUP;

	if (flags & _PTHREAD_QOS_PARALLELISM_REALTIME) {
		if (qos != THREAD_QOS_UNSPECIFIED)
			return -EINVAL;
	} else if (qos == THREAD_QOS_UNSPECIFIED || qos >= THREAD_QOS_LAST) {
		return -EINVAL;
	}

	int active;
	unsigned long size = sizeof(active);
	long status = sys_sysctlbyname("hw.activecpu", sizeof("hw.activecpu") - 1,
		&active, &size, NULL, 0);
	if (status != 0)
		return status;
	if (flags & _PTHREAD_QOS_PARALLELISM_COUNT_LOGICAL)
		return active;

	int physical;
	size = sizeof(physical);
	status = sys_sysctlbyname("hw.physicalcpu", sizeof("hw.physicalcpu") - 1,
		&physical, &size, NULL, 0);
	if (status != 0)
		return status;

	// Physical parallelism cannot exceed the number of logical CPUs available
	// to this process.
	return physical < active ? physical : active;
}

long sys_bsdthread_ctl(long command, void* arg1, void* arg2, void* arg3)
{
	if (command == BSDTHREAD_CTL_DARLING_RPC_RING_CLEANUP) {
		dserver_ring_thread_exit();
	} else if (command == BSDTHREAD_CTL_DARLING_RPC_RING_ENABLE) {
		dserver_ring_enable();
	}
	if (command == BSDTHREAD_CTL_QOS_MAX_PARALLELISM) {
		if (arg3 != NULL)
			return -EINVAL;
		return qos_max_parallelism((thread_qos_t)(uintptr_t)arg1, (uintptr_t)arg2);
	}
	if (command != BSDTHREAD_CTL_SET_SELF)
		return 0;

	uintptr_t flags = (uintptr_t)arg3;
	long qos_error = 0;
	long voucher_error = 0;
	if (flags & _PTHREAD_SET_SELF_QOS_FLAG)
		qos_error = set_self_qos((pthread_priority_t)(uintptr_t)arg1);
	if (flags & _PTHREAD_SET_SELF_VOUCHER_FLAG)
		voucher_error = set_self_voucher((mach_port_name_t)(uintptr_t)arg2);
	if (qos_error && voucher_error)
		return -EBADMSG;
	return qos_error ? qos_error : voucher_error;
}
