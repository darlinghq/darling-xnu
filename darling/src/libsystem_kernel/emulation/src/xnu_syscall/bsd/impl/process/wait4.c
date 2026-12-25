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

int wait_start_stop_event(int pid, bool stopped, bool continued, bool consume, int* event, bool* pending)
{
	const uint32_t flags = (stopped ? 1 : 0) | (continued ? 2 : 0);
	const int target = pid > 0 ? pid : -1;
	int pgid = 0;
	int after = 0;

	*pending = false;
	if (flags == 0)
		return 0;
	if (pid == 0)
		pgid = LINUX_SYSCALL(__NR_getpgid, 0);
	else if (pid < -1)
		pgid = -pid;

	for (;;)
	{
		int32_t child = 0, found = 0;
		bool more = false;

		if (dserver_rpc_start_stop_wait(target, after, flags, &child, &found, &more) < 0)
			return 0;
		if (more)
			*pending = true;
		if (child == 0)
			return 0;
		if (pgid != 0 && LINUX_SYSCALL(__NR_getpgid, child) != pgid)
		{
			after = child;
			continue;
		}
		if (consume)
		{
			int32_t taken = 0;

			if (dserver_rpc_start_stop_wait(child, 0, flags | 4, &taken, &found, &more) < 0)
				return 0;
			if (taken == 0)
				continue; // another waiter took it
		}
		*event = found;
		return child;
	}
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

	// A child started suspended waits for SIGCONT without a Linux stop (see sigexc_setup), so Linux reports neither
	// its stop nor its resume; darlingserver does. While such a child is about to stop or is stopped, a wait that
	// asks for these events polls in the same way.
	const bool want_stopped = options & (BSD_WUNTRACED | BSD_WSTOPPED);
	const bool want_continued = options & BSD_WCONTINUED;
	const int base_linux_options = linux_options;

restart:
	if (want_stopped || want_continued)
	{
		int event = 0;
		bool pending = false;

		ret = wait_start_stop_event(pid, want_stopped, want_continued, !(options & BSD_WNOWAIT), &event, &pending);
		if (ret > 0)
		{
			// stopped without a signal, as XNU reports a suspended start; continued as by SIGCONT
			*status = (event == 1) ? 0x7f : (0x7f | (0x13 << 8));
			if (rusage != NULL)
				__builtin_memset(rusage, 0, sizeof(struct rusage));
			return ret;
		}
		linux_options = (poll_tracees || pending) ? (base_linux_options | LINUX_WNOHANG) : base_linux_options;
	}
	else if (poll_tracees)
		linux_options = base_linux_options | LINUX_WNOHANG;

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
	if (ret == 0 && (linux_options & LINUX_WNOHANG) && !nohang)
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
		*status = (*status & 0x7f) | (signal << 8);
	}

	return ret;
}
