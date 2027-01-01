#include <darling/emulation/xnu_syscall/bsd/impl/signal/kill.h>

#include <stdbool.h>
#include <sys/errno.h>
#include <sys/signal.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/signal/duct_signals.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/other/mach/lkm.h>
#include <darling/emulation/linux_premigration/signal/sigexc.h>

#include <darlingserver/rpc.h>

extern int getpid(void);

// The Linux signal that stands for `signum` sent to `pid`, or a negative errno.
static int linux_signal_for(int pid, int signum)
{
	int linux_signum;

	// If we're stopping a process we're debugging, do an emulated SIGSTOP
	// so that the tracee has a chance to talk to us before stopping.
	/*if (signum == SIGSTOP && pid > 0)
	{
		int tracer = lkm_call(NR_get_tracer, (void*)(long)pid);
		if (tracer == getpid())
		{
			linux_sigqueue(pid, SIGNAL_SIGEXC_THUPDATE, -LINUX_SIGSTOP);
			return 0;
		}
	}*/

	linux_signum = signum_bsd_to_linux(signum);
	if (signum && !linux_signum)
		return -EINVAL;

	// A process whose signals are reported to a debugger has to handle a SIGSTOP itself (SIGSTKFLT). Any other is
	// stopped by the kernel, which also keeps the order: a SIGCONT that follows ends the stop. For a process group
	// the question is whether there is any such process.
	bool reported = false;
	if (signum == SIGSTOP && dserver_rpc_signals_reported(pid > 0 ? pid : 0, &reported) >= 0 && !reported)
		linux_signum = LINUX_SIGSTOP;

	return linux_signum;
}

long sys_kill(int pid, int signum, int posix)
{
	int linux_signum = linux_signal_for(pid, signum);
	if (linux_signum < 0)
		return linux_signum;

	int ret = LINUX_SYSCALL(__NR_kill, pid, linux_signum);
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);

	return ret;
}

long sys_pidfd_kill(int pidfd, int pid, int signum)
{
	int linux_signum = linux_signal_for(pid, signum);
	if (linux_signum < 0)
		return linux_signum;

	int ret = LINUX_SYSCALL(__NR_pidfd_send_signal, pidfd, linux_signum, 0, 0);
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);

	return ret;
}
