#define PRIVATE 1
#define __PTHREAD_EXPOSE_INTERNALS__

#include <darling/emulation/xnu_syscall/bsd/impl/bsdthread/bsdthread_ctl.h>

#include <mach/kern_return.h>
#include <pthread/qos_private.h>
#include <stdint.h>
#include <sys/errno.h>

#include <darling/emulation/conversion/errno.h>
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

long sys_bsdthread_ctl(long command, void* arg1, void* arg2, void* arg3)
{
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
