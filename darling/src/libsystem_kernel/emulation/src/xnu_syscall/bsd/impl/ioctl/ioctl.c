#include <darling/emulation/xnu_syscall/bsd/impl/ioctl/ioctl.h>

#include <sys/ioctl.h>
#include <sys/kern_control.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/kernel_control.h>
#include <sys/errno.h>
#include <stddef.h>
#include <stdbool.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/xnu_syscall/bsd/helper/ioctl/termios.h>
#include <darling/emulation/xnu_syscall/bsd/helper/ioctl/filio.h>
#include <darling/emulation/xnu_syscall/bsd/helper/ioctl/termios.h>
#include <darling/emulation/xnu_syscall/bsd/helper/ioctl/socket.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bpf/bpf_device.h>

#define IOCTL_STEP(x) { int state, retval; state = (x); \
	if (state == IOCTL_HANDLED) return retval; }

// Emulated ioctl implementation
long sys_ioctl(int fd, int cmd, void* arg)
{
	if ((unsigned)cmd == CTLIOCGINFO)
		return kernel_control_ioctl(fd, arg);
	IOCTL_STEP(bpf_device_ioctl(fd, cmd, arg, &retval));
	IOCTL_STEP(handle_filio(fd, cmd, arg, &retval));
	IOCTL_STEP(handle_socket(fd, cmd, arg, &retval));
	IOCTL_STEP(handle_termios(fd, cmd, arg, &retval));
	
run_ioctl:
	return __real_ioctl(fd, cmd, arg);
}
