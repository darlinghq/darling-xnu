#include <darling/emulation/xnu_syscall/bsd/impl/misc/memorystatus_get_level.h>

#include <sys/errno.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/iovec.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/sysctl_vm.h>

// memorystatus_get_level (syscall 453): the value of kern.memorystatus_level (bsd/kern/kern_memorystatus.c).
// Test: darling/tests/memorystatus-pressure.c

long sys_memorystatus_get_level(int* level)
{
	int value = 0;
	int status = _sysctl_memorystatus_level(&value);
	if (status < 0)
		return status;

	// XNU fails a bad pointer with EFAULT. A plain store would crash, so Linux does the copy.
	struct linux_iovec from = { (LINUX_PTR(void*)) &value, sizeof(value) };
	struct linux_iovec to = { (LINUX_PTR(void*)) level, sizeof(value) };
	long copied = LINUX_SYSCALL(__NR_process_vm_writev, LINUX_SYSCALL0(__NR_getpid), &from, 1, &to, 1, 0);
	if (copied < 0)
		return errno_linux_to_bsd(copied);

	return (copied == sizeof(value)) ? 0 : -EFAULT;
}
