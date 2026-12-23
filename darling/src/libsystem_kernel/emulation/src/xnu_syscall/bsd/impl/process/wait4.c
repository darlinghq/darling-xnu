#include <darling/emulation/xnu_syscall/bsd/impl/process/wait4.h>

#include <sys/signal.h>
#include <stddef.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/conversion/process/wait4.h>
#include <darling/emulation/conversion/process/rusage.h>
#include <darling/emulation/conversion/signal/duct_signals.h>
#include <darling/emulation/linux_premigration/signal/sigexc.h>
#include <darling/emulation/xnu_syscall/bsd/impl/misc/ptrace.h>
#include <darling/emulation/other/mach/lkm.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darlingserver/rpc.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bsdthread/cancelable.h>

extern int getpid(void);

static long sys_wait4_common(int pid, int* status, int options, void* rusage, bool cancelable);

long sys_wait4(int pid, int* status, int options, void* rusage)
{
	CANCELATION_POINT();
	return sys_wait4_common(pid, status, options, rusage, true);
}

long sys_wait4_nocancel(int pid, int* status, int options, void* rusage)
{
	return sys_wait4_common(pid, status, options, rusage, false);
}

static long sys_wait4_common(int pid, int* status, int options, void* rusage, bool cancelable)
{
	int ret, linux_options;
	int mystatus;

	// We always need status even if the caller doesn't
	if (status == NULL)
		status = &mystatus;

	linux_options = waitopts_bsd_to_linux(options);

	// A process this one attached to with ptrace can be held in a signal exception, which XNU reports as a stop but
	// Linux does not see (it runs its signal handler meanwhile) and does not wake a blocked wait4() for. So a wait
	// that can see such a process polls: it asks for the stop, then for the Linux events without blocking, and sleeps
	// between rounds (1 ms at first, up to 20 ms) if the caller did not ask for WNOHANG. Only processes attached with
	// PT_ATTACH/PT_ATTACHEXC are covered; a PT_TRACE_ME child with PT_SIGEXC is not (its tracer is not recorded here).
	const bool nohang = options & BSD_WNOHANG;
	const bool poll_tracees = ptrace_has_tracee(pid);
	long sleep_ns = 1000000;

	if (poll_tracees)
		linux_options |= LINUX_WNOHANG;

restart:
	if (poll_tracees)
	{
		ret = ptrace_wait_tracee_stop(pid, status);
		if (ret > 0)
			return ret;
	}
	ret = LINUX_SYSCALL_C(cancelable, __NR_wait4, pid, status, linux_options, rusage);
	// only Linux's wait4 writes rusage, and only when it reports a child
	if (ret > 0)
		rusage_linux_to_bsd(rusage);
	if (ret == -LINUX_ECHILD)
	{
		// A process this one attached to with ptrace is not a Linux child,
		// but XNU lets the tracer wait for it.
		ret = ptrace_wait_tracee(pid, status, nohang || poll_tracees);
		if (ret == 0 && (nohang || !poll_tracees))
			return 0;
	}
	if (ret == 0 && poll_tracees && !nohang)
	{
		struct { long tv_sec; long tv_nsec; } nap = { 0, sleep_ns };
		long slept = LINUX_SYSCALL_C(cancelable, __NR_nanosleep, &nap, NULL);

		// as the blocking Linux wait4 it replaces, the nap ends with EINTR when a signal handler ran or the thread is
		// being canceled
		if (slept < 0)
			return errno_linux_to_bsd(slept);
		sleep_ns = (sleep_ns * 2 > 20000000) ? 20000000 : sleep_ns * 2;
		goto restart;
	}
	if (ret < 0)
		return errno_linux_to_bsd(ret);
	if (ret == 0)
		return 0; // WNOHANG and nothing to report: *status was not written

	if ((*status & 0x7f) != 0x7f) // process terminated
	{
		int signum;

		signum = *status & 0x7f;
		*status &= ~0x7f;
		*status |= signum_linux_to_bsd(signum);
		// gone: nothing left to poll for (the slot would make every later wait4 of this process poll)
		ptrace_forget_tracee(ret);
	}
	else if (*status == 0xffff) // Linux: __W_CONTINUED
		*status = 0x7f | (0x13 << 8);
	else if ((*status & 0x7f) == 0x7f) // process stopped
	{
		int signal = *status >> 8;
		signal = signum_linux_to_bsd(signal);
		// A process started with POSIX_SPAWN_START_SUSPENDED stops itself with a SIGSTOP of its own making. Like on
		// macOS, where such a process is suspended and not stopped by a signal, it is reported as stopped without one.
		if (signal == SIGSTOP)
		{
			bool at_start = false;
			if (dserver_rpc_stopped_at_start(ret, &at_start) >= 0 && at_start)
				signal = 0;
		}
		*status = (*status & 0x7f) | (signal << 8);
	}

	return ret;
}
