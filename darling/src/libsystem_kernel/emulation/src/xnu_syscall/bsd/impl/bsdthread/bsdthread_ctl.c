#include <darling/emulation/xnu_syscall/bsd/impl/bsdthread/bsdthread_ctl.h>
#include <darling/emulation/linux_premigration/resources/dserver-rpc-ring.h>
#include <darling/emulation/common/tsd.h>

long sys_bsdthread_ctl(long command, void* arg1, void* arg2, void* arg3) {
	if (command == BSDTHREAD_CTL_DARLING_RPC_RING_CLEANUP) {
		dserver_ring_thread_exit();
	} else if (command == BSDTHREAD_CTL_DARLING_RPC_RING_ENABLE) {
		dserver_ring_enable();
	}
	return 0;
};
