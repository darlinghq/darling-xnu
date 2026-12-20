#include <darling/emulation/xnu_syscall/bsd/impl/signal/sigaction.h>

#include <stddef.h>
#include <sys/errno.h>
#include <sys/signal.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/linux_premigration/signal/sigexc.h>

#include <darlingserver/rpc.h>

static int sigflags_bsd_to_linux(int flags);
extern void sig_restorer(void);

extern void* memcpy(void* dest, const void* src, __SIZE_TYPE__ len);
extern void* memset(void* dest, int v, __SIZE_TYPE__ len);

static void handler_linux_to_bsd_wrapper(int linux_signum, struct linux_siginfo* info, void* ctxt);

// Libc uses only one trampoline
void (*sa_tramp)(void*, int, int, struct bsd_siginfo*, void*) = 0;
bsd_sig_tramp sig_tramps[32] = {0};
bsd_sig_handler* sig_handlers[32];
// The Darwin flags given to sigaction(). A signal never set reports no flags, not even SA_RESTART.
int sig_flags[32];
unsigned int sig_masks[32];

static int sigflags_reported(int linux_signum);

long sys_sigaction(int signum, const struct bsd___sigaction* nsa, struct bsd_sigaction* osa)
{
	int ret, linux_signum;
	struct linux_sigaction sa, olsa;

	linux_signum = signum_bsd_to_linux(signum);
	if (linux_signum == 0)
	{
		// Some software (e.g. Node.js) tries to set up handlers for all signals by
		// walking through all signal numbers incrementally. They end up hitting
		// signals that don't exist on Linux and then bail out if they receive
		// an error.
		// Fake that everyting is all right.

		if (osa != NULL)
			memset(osa, 0, sizeof(*osa));
		
		return 0;
	}

	// The kernel itself acts on whether these signals are ignored (SIGCHLD: children are
	// reaped; SIGTTOU and SIGTTIN: a background process group may call tcsetpgrp() and gets
	// EIO from read()), so their Linux disposition is what the application asked for.
	if (nsa != NULL && (linux_signum == LINUX_SIGCHLD || linux_signum == LINUX_SIGTTOU
			|| linux_signum == LINUX_SIGTTIN))
	{
		sa_tramp = nsa->sa_tramp;
		if (nsa->sa_sigaction != XNU_SIG_DFL && nsa->sa_sigaction != XNU_SIG_IGN
				&& nsa->sa_sigaction != XNU_SIG_ERR)
		{
			sa.sa_sigaction = &handler_linux_to_bsd_wrapper;
		}
		else
			sa.sa_sigaction = (linux_sig_handler*) nsa->sa_sigaction;

		{
			linux_sigset_t sa_mask;
			sigset_bsd_to_linux(&nsa->sa_mask, &sa_mask);
			sa.sa_mask = sa_mask;
		}
		sa.sa_flags = sigflags_bsd_to_linux(nsa->sa_flags) | LINUX_SA_RESTORER;
		sa.sa_restorer = sig_restorer;

		ret = LINUX_SYSCALL(__NR_rt_sigaction, linux_signum,
			(nsa != NULL) ? &sa : NULL, &olsa,
			sizeof(sa.sa_mask));

		if (ret < 0)
			return errno_linux_to_bsd(ret);

		if (osa != NULL)
		{
			if ((linux_sig_handler*) olsa.sa_sigaction == handler_linux_to_bsd_wrapper)
				osa->sa_sigaction = sig_handlers[linux_signum];
			else // values such as SIG_DFL
				osa->sa_sigaction = (bsd_sig_handler*) olsa.sa_sigaction;
			{
				const linux_sigset_t olsa_mask = olsa.sa_mask;
				sigset_linux_to_bsd(&olsa_mask, &osa->sa_mask);
			}
			osa->sa_flags = sigflags_reported(linux_signum);
		}
	}
	else
	{
		ret = 0;

		if (osa != NULL)
		{
			osa->sa_sigaction = sig_handlers[linux_signum];
			if (linux_signum == LINUX_SIGTTIN || linux_signum == LINUX_SIGTTOU)
			{
				// An ignored terminal signal can survive exec before this image
				// has saved a guest action. Do not expose a native handler.
				ret = LINUX_SYSCALL(__NR_rt_sigaction, linux_signum, NULL, &olsa, sizeof(olsa.sa_mask));
				if (ret < 0)
					return errno_linux_to_bsd(ret);
				bsd_sig_handler* previous = (bsd_sig_handler*) olsa.sa_sigaction;
				if (previous == XNU_SIG_DFL || previous == XNU_SIG_IGN)
					osa->sa_sigaction = previous;
			}
			osa->sa_flags = sigflags_reported(linux_signum);
			// as XNU keeps it: SIGKILL and SIGSTOP cannot be blocked
			osa->sa_mask = sig_masks[linux_signum] & ~((1u << (SIGKILL - 1)) | (1u << (SIGSTOP - 1)));
		}
	}
	
	if (nsa != NULL && ret >= 0)
	{
		// __simple_printf("Saving handler for signal %d: %p\n", linux_signum, nsa->sa_sigaction);
		sig_handlers[linux_signum] = nsa->sa_sigaction;
		sig_tramps[linux_signum] = nsa->sa_tramp;
		sig_flags[linux_signum] = nsa->sa_flags;
		// XNU's SIGCHLD set to SIG_IGN reaps children as with SA_NOCLDWAIT, and reports that flag
		if (linux_signum == LINUX_SIGCHLD && nsa->sa_sigaction == XNU_SIG_IGN)
			sig_flags[linux_signum] |= BSD_SA_NOCLDWAIT;
		sig_masks[linux_signum] = nsa->sa_mask;

		if (sigexc_handles_signal(linux_signum))
		{
			bool has_handler = nsa->sa_sigaction != XNU_SIG_DFL && nsa->sa_sigaction != XNU_SIG_IGN
					&& nsa->sa_sigaction != XNU_SIG_ERR;
			sigexc_set_disposition(linux_signum, has_handler, nsa->sa_flags);
		}
	}

	return 0;
}

#if 0
long sys_sigaction(int signum, const struct bsd___sigaction* nsa, struct bsd_sigaction* osa)
{
	int ret, linux_signum;
	struct linux_sigaction sa, olsa;

	linux_signum = signum_bsd_to_linux(signum);
	if (linux_signum == 0)
	{
		// Some software (e.g. Node.js) tries to set up handlers for all signals by
		// walking through all signal numbers incrementally. They end up hitting
		// signals that don't exist on Linux and then bail out if they receive
		// an error.
		// Fake that everyting is all right.

		if (osa != NULL)
			memset(osa, 0, sizeof(*osa));
		
		return 0;
	}

	if (nsa != NULL)
	{
		sa_tramp = nsa->sa_tramp;
		/*if (darling_am_i_ptraced())
		{
			sa.sa_sigaction = &sigexc_handler;
		}
		else*/ if (nsa->sa_sigaction != SIG_DFL && nsa->sa_sigaction != SIG_IGN
				&& nsa->sa_sigaction != SIG_ERR)
		{
			sa.sa_sigaction = &handler_linux_to_bsd;
		}
		else
			sa.sa_sigaction = (linux_sig_handler*) nsa->sa_sigaction;

		{
			linux_sigset_t sa_mask;
			sigset_bsd_to_linux(&nsa->sa_mask, &sa_mask);
			sa.sa_mask = sa_mask;
		}
		sa.sa_flags = sigflags_bsd_to_linux(nsa->sa_flags) | LINUX_SA_RESTORER;
		sa.sa_restorer = sig_restorer;
	}

	ret = LINUX_SYSCALL(__NR_rt_sigaction, linux_signum,
			(nsa != NULL) ? &sa : NULL, &olsa,
			sizeof(sa.sa_mask));
	if (ret < 0)
		return errno_linux_to_bsd(ret);

	if (osa != NULL)
	{
		if (olsa.sa_sigaction == handler_linux_to_bsd)
			osa->sa_sigaction = sig_handlers[linux_signum];
		else // values such as SIG_DFL
			osa->sa_sigaction = (bsd_sig_handler*) olsa.sa_sigaction;
		{
			const linux_sigset_t olsa_mask = olsa.sa_mask;
			sigset_linux_to_bsd(&olsa_mask, &osa->sa_mask);
		}
		osa->sa_flags = sigflags_linux_to_bsd(olsa.sa_flags);
	}
	
	if (nsa != NULL && ret >= 0)
	{
		//  __simple_printf("Saving handler for signal %d: %d\n", linux_signum, nsa->sa_sigaction);
		sig_handlers[linux_signum] = nsa->sa_sigaction;
		sig_flags[linux_signum] = sa.sa_flags;
		sig_masks[linux_signum] = sa.sa_mask;
	}

	return 0;
}
#endif

static void handler_linux_to_bsd_wrapper(int linux_signum, struct linux_siginfo* info, void* ctxt) {
	if (ctxt != NULL)
		sigexc_unpark_abandoned_altstack((struct linux_ucontext*) ctxt);
	sigexc_interrupt_enter(false);
	// the mask the kernel applied for the application's handler
	linux_sigset_t mask;
	LINUX_SYSCALL(__NR_rt_sigprocmask, 0 /* LINUX_SIG_BLOCK */, NULL, &mask, sizeof(mask));
	sigexc_run_app_handler(linux_signum, info, (struct linux_ucontext*) ctxt, &mask);
	restart_if_in_restartable_range((struct linux_ucontext*) ctxt);
	dserver_rpc_interrupt_exit();
};

// The flags XNU's sigaction() reports for the old action (bsd/kern/kern_sig.c): the ones it keeps per
// signal, never SA_RESETHAND, and SA_NOCLDSTOP and SA_NOCLDWAIT for SIGCHLD only.
static int sigflags_reported(int linux_signum)
{
	int flags = sig_flags[linux_signum] & (BSD_SA_ONSTACK | BSD_SA_RESTART | BSD_SA_SIGINFO | BSD_SA_NODEFER);
	if (linux_signum == LINUX_SIGCHLD)
		flags |= sig_flags[linux_signum] & (BSD_SA_NOCLDSTOP | BSD_SA_NOCLDWAIT);
	return flags;
}

static int sigflags_bsd_to_linux(int flags)
{
	int linux_flags = LINUX_SA_SIGINFO;

	if (flags & BSD_SA_NOCLDSTOP)
		linux_flags |= LINUX_SA_NOCLDSTOP;
	if (flags & BSD_SA_NOCLDWAIT)
		linux_flags |= LINUX_SA_NOCLDWAIT;
	if (flags & BSD_SA_ONSTACK)
		linux_flags |= LINUX_SA_ONSTACK;
	if (flags & BSD_SA_NODEFER)
		linux_flags |= LINUX_SA_NODEFER;
	if (flags & BSD_SA_RESETHAND)
		linux_flags |= LINUX_SA_RESETHAND;
	if (flags & BSD_SA_RESTART)
		linux_flags |= LINUX_SA_RESTART;

	return linux_flags;
}
