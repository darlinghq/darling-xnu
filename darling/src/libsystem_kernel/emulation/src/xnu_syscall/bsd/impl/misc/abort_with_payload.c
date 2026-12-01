#include <darling/emulation/xnu_syscall/bsd/impl/misc/abort_with_payload.h>

#include <sys/signal.h>
#include <sys/errno.h>

#include <darling/emulation/xnu_syscall/bsd/impl/signal/kill.h>
#include <darling/emulation/conversion/signal/duct_signals.h>
#include <darling/emulation/conversion/signal/sigaction.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

// Directs a signal at the calling thread only. kill(0, ...) would signal the whole
// process group, and the group of a program started from a shell includes the
// shell and the other members of its job.
static void signal_self_thread(int linux_signum)
{
	int pid = LINUX_SYSCALL(__NR_getpid);
	int tid = LINUX_SYSCALL(__NR_gettid);
	LINUX_SYSCALL(__NR_tgkill, pid, tid, linux_signum);
}

long sys_abort_with_payload(unsigned int reason_namespace, unsigned long long reason_code, void *payload, unsigned int payload_size, const char *reason_string, unsigned long long reason_flags)
{
	__simple_printf("abort_with_payload: reason: %s; code: %llu\n",
	                reason_string ? reason_string : "(null)", reason_code);

	const linux_sigset_t abrt_bit = 1ull << (LINUX_SIGABRT - 1);
	linux_sigset_t blocked = 0;
	LINUX_SYSCALL(__NR_rt_sigprocmask, 0 /* SIG_BLOCK: query only */, NULL, &blocked, sizeof(blocked));

	if (!(blocked & abrt_bit))
	{
		// Raise SIGABRT on the calling thread with the disposition the program has
		// set up, so that a handler or a debugger sees it.
		signal_self_thread(LINUX_SIGABRT);

		// QUIRK: if SIGABRT is ignored or its handler returns, the call still does
		// not return, and the process dies of SIGKILL (the exit reason being carried
		// by a terminate_with_payload() on itself).
		// Evidence: black-box observation on macOS 26.7.3 (tier 2), and the public
		// xnu sources, which show abort_with_payload() posting SIGABRT to the
		// calling thread and a libsystem fallback terminating the process.
		// Test: abort-with-payload-own-process (the "ignored" and "handled" cases).
		signal_self_thread(LINUX_SIGKILL);
	}

	// SIGABRT is blocked, so it could not be delivered: restore the default action,
	// unblock it and signal again, the way abort() does.
	struct linux_sigaction sa;
	sa.sa_sigaction = NULL; // SIG_DFL
	sa.sa_flags = 0;
	sa.sa_restorer = NULL;
	sa.sa_mask = 0;
	LINUX_SYSCALL(__NR_rt_sigaction, LINUX_SIGABRT, &sa, NULL, sizeof(sa.sa_mask));
	LINUX_SYSCALL(__NR_rt_sigprocmask, 1 /* SIG_UNBLOCK */, &abrt_bit, NULL, sizeof(abrt_bit));
	signal_self_thread(LINUX_SIGABRT);

	LINUX_SYSCALL1(__NR_exit_group, 128 + SIGABRT);
	__builtin_unreachable();
}

long sys_terminate_with_payload(int pid, unsigned int reason_namespace, unsigned long long reason_code, void *payload, unsigned int payload_size, const char *reason_string, unsigned long long reason_flags)
{
	// Unlike kill(), this syscall accepts only a positive process ID.
	// Match terminate_with_payload_internal before reading the reason string.
	if (pid <= 0)
		return -EINVAL;

	__simple_printf("terminate_with_payload: pid=%d reason: %s; code: %llu\n",
	                pid, reason_string ? reason_string : "(null)", reason_code);
	// sys_kill already translates Linux failures to negative Darwin errno.
	return sys_kill(pid, SIGKILL, 1);
}
