#include <darling/emulation/xnu_syscall/bsd/impl/process/waitid.h>

#include <stddef.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bsdthread/cancelable.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/process/wait4.h>
#include <darling/emulation/conversion/signal/duct_signals.h>
#include <darling/emulation/xnu_syscall/bsd/impl/process/wait4.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darlingserver/rpc.h>

static void siginfo_linux_to_bsd(const linux_siginfo_t* linux_si, siginfo_t* si);

static long sys_waitid_common(int idtype, int id, siginfo_t* si, int options, bool cancelable);

long sys_waitid(int idtype, int id, siginfo_t* si, int options)
{
    CANCELATION_POINT();
    return sys_waitid_common(idtype, id, si, options, true);
}

long sys_waitid_nocancel(int idtype, int id, siginfo_t* si, int options)
{
	return sys_waitid_common(idtype, id, si, options, false);
}

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN
// linux_abi_call() converts the 32 words of the siginfo that the kernel writes
_Static_assert(sizeof(linux_siginfo_t) == 128, "i386 siginfo");
#endif

static long sys_waitid_common(int idtype, int id, siginfo_t* si, int options, bool cancelable)
{
	int ret, linux_options;

	linux_options = waitopts_bsd_to_linux(options);

	// The stop at start-up of a child started suspended and its resume come from darlingserver, not from Linux (see
	// wait4); while one may still come, a blocking wait polls.
	const bool want_stopped = options & BSD_WSTOPPED;
	const bool want_continued = options & BSD_WCONTINUED;
	const bool nohang = options & BSD_WNOHANG;
	const int base_linux_options = linux_options;
	const int pid = (idtype == 1 /* P_PID */) ? id : (idtype == 2 /* P_PGID */) ? -id : -1;
	long sleep_ns = 1000000;
	linux_siginfo_t linux_si;

restart:
	if ((want_stopped || want_continued) && (idtype == 0 /* P_ALL */ || id > 0))
	{
		int event = 0;
		bool pending = false;

		ret = wait_start_stop_event(pid, want_stopped, want_continued, !(options & BSD_WNOWAIT), &event, &pending);
		if (ret > 0)
		{
			if (si != NULL)
			{
				__builtin_memset(si, 0, sizeof(*si));
				si->si_signo = SIGCHLD;
				si->si_code = (event == 1) ? CLD_STOPPED : CLD_CONTINUED;
				si->si_pid = ret;
				si->si_status = (event == 1) ? 0 : SIGCONT;
			}
			return 0;
		}
		linux_options = pending ? (base_linux_options | LINUX_WNOHANG) : base_linux_options;
	}

	__builtin_memset(&linux_si, 0, sizeof(linux_si));
	ret = LINUX_SYSCALL_C(cancelable, __NR_waitid, idtype, id, &linux_si, linux_options);
	if (ret == 0 && linux_si.linux_si_pid == 0 && (linux_options & LINUX_WNOHANG) && !nohang)
	{
		struct { long tv_sec; long tv_nsec; } nap = { 0, sleep_ns };
		long slept = LINUX_SYSCALL_C(cancelable, __NR_nanosleep, &nap, NULL);

		// as the blocking Linux waitid it replaces, the nap ends with EINTR when a signal handler ran
		if (slept < 0)
			return errno_linux_to_bsd(slept);
		sleep_ns = (sleep_ns * 2 > 20000000) ? 20000000 : sleep_ns * 2;
		goto restart;
	}
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	// reaped: a process that traces the child learns its status from darlingserver, as in wait4
	if (linux_si.linux_si_pid != 0 && !(options & BSD_WNOWAIT))
	{
		const int value = linux_si.linux_si_status;

		if (linux_si.si_code == CLD_EXITED)
			dserver_rpc_child_reaped(linux_si.linux_si_pid, (value & 0xff) << 8);
		else if (linux_si.si_code == CLD_KILLED || linux_si.si_code == CLD_DUMPED)
			dserver_rpc_child_reaped(linux_si.linux_si_pid,
				signum_linux_to_bsd(value) | (linux_si.si_code == CLD_DUMPED ? 0x80 : 0));
	}

	if (si != NULL)
	{
		siginfo_linux_to_bsd(&linux_si, si);
	}

	return ret;
}

static void siginfo_linux_to_bsd(const linux_siginfo_t* linux_si, siginfo_t* si)
{
	si->si_signo = signum_linux_to_bsd(linux_si->si_signo);
	si->si_errno = errno_linux_to_bsd(linux_si->si_errno);
	si->si_code = linux_si->si_code;
	si->si_pid = linux_si->linux_si_pid;
	si->si_uid = linux_si->linux_si_uid;
	si->si_status = linux_si->linux_si_status;
	si->si_addr = linux_si->linux_si_addr;
	si->si_value = linux_si->linux_si_value;
	si->si_band = linux_si->linux_si_band;
}
