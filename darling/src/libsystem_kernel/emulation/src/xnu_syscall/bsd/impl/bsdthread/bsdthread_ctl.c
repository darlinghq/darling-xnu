#include <darling/emulation/xnu_syscall/bsd/impl/bsdthread/bsdthread_ctl.h>

#include <mach/kern_return.h>
#include <pthread/qos_private.h>
#include <stdint.h>
#include <sys/errno.h>

#include <darling/emulation/conversion/errno.h>
#include <darlingserver/rpc.h>

#define __PTHREAD_EXPOSE_INTERNALS__
#include <pthread/bsdthread_private.h>

static long set_self_voucher(mach_port_name_t voucher)
{
	int status = dserver_rpc_thread_set_voucher(voucher);
	if (status < 0)
		return errno_linux_to_bsd(status);
	return status == KERN_SUCCESS ? 0 : -ENOENT;
}

long sys_bsdthread_ctl(long command, void* arg1, void* arg2, void* arg3)
{
	if (command == BSDTHREAD_CTL_SET_SELF &&
			((uintptr_t)arg3 & _PTHREAD_SET_SELF_VOUCHER_FLAG))
		return set_self_voucher((mach_port_name_t)(uintptr_t)arg2);
	return 0;
}
