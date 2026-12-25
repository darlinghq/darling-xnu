#include <darling/emulation/xnu_syscall/bsd/impl/misc/memorystatus_control.h>

#include <sys/errno.h>
#include <sys/kern_memorystatus.h>

#include <darling/emulation/xnu_syscall/bsd/impl/unistd/geteuid.h>

// memorystatus_control (syscall 440) is the interface to the jetsam and freezer bookkeeping of the xnu kernel
// (bsd/kern/kern_memorystatus.c), which Darling does not have. As there, all but the freezability queries need the
// superuser (or an entitlement, which Darling does not check), so that an unprivileged caller such as top gets the
// EPERM it gets on macOS. What the superuser or the queries would need the bookkeeping for fails with ENOSYS.
// Test: darling/tests/memorystatus-syscall.c

long sys_memorystatus_control(uint32_t command, int32_t pid, uint32_t flags, void* buffer, size_t buffersize)
{
	(void) pid;
	(void) flags;
	(void) buffer;
	(void) buffersize;

	switch (command)
	{
		case MEMORYSTATUS_CMD_SET_PROCESS_IS_FREEZABLE:
		case MEMORYSTATUS_CMD_GET_PROCESS_IS_FREEZABLE:
		case MEMORYSTATUS_CMD_GET_PROCESS_IS_FROZEN:
			break;

		default:
			if (sys_geteuid() != 0)
				return -EPERM;
			break;
	}

	return -ENOSYS;
}
