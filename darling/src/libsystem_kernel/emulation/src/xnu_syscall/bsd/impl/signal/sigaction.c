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
extern void ksyn_block_signals(unsigned long long* old);
extern void ksyn_restore_signals(const unsigned long long* old);

static void handler_linux_to_bsd_wrapper(int linux_signum, struct linux_siginfo* info, void* ctxt);

// Libc uses only one trampoline
void (*sa_tramp)(void*, int, int, struct bsd_siginfo*, void*) = 0;
bsd_sig_tramp sig_tramps[32] = {0};
bsd_sig_handler* sig_handlers[32];
// The Darwin flags given to sigaction(). A signal never set reports no flags, not even SA_RESTART.
int sig_flags[32];
unsigned int sig_masks[32];

// Held, with signals blocked, while the action for SIGCHLD follows a kqueue filter that came or went.
static int watch_change_lock;

static int sigflags_reported(int linux_signum);
static int install_native_action(int linux_signum, struct linux_sigaction* old);
static void save_action(int linux_signum, const struct bsd___sigaction* nsa);

long sys_sigaction(int signum, const struct bsd___sigaction* nsa, struct bsd_sigaction* osa)
{
	int ret, linux_signum;
	struct linux_sigaction olsa;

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
		bsd_sig_handler* previous_handler = sig_handlers[linux_signum];
		int previous_flags = sigflags_reported(linux_signum);

		sa_tramp = nsa->sa_tramp;
		save_action(linux_signum, nsa);
		// A filter that changes the action either sees the one just saved, or is waited for.
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
		while (__atomic_load_n(&watch_change_lock, __ATOMIC_SEQ_CST) != 0)
			LINUX_SYSCALL0(__NR_sched_yield);
		ret = install_native_action(linux_signum, &olsa);

		if (ret < 0)
			return errno_linux_to_bsd(ret);

		if (osa != NULL)
		{
			if ((linux_sig_handler*) olsa.sa_sigaction == handler_linux_to_bsd_wrapper)
				osa->sa_sigaction = previous_handler;
			else // values such as SIG_DFL
				osa->sa_sigaction = (bsd_sig_handler*) olsa.sa_sigaction;
			{
				const linux_sigset_t olsa_mask = olsa.sa_mask;
				sigset_linux_to_bsd(&olsa_mask, &osa->sa_mask);
			}
			osa->sa_flags = previous_flags;
		}
		return 0;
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
		save_action(linux_signum, nsa);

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

static void save_action(int linux_signum, const struct bsd___sigaction* nsa)
{
	sig_handlers[linux_signum] = nsa->sa_sigaction;
	sig_tramps[linux_signum] = nsa->sa_tramp;
	sig_flags[linux_signum] = nsa->sa_flags;
	// XNU's SIGCHLD set to SIG_IGN reaps children as with SA_NOCLDWAIT, and reports that flag
	if (linux_signum == LINUX_SIGCHLD && nsa->sa_sigaction == XNU_SIG_IGN)
		sig_flags[linux_signum] |= BSD_SA_NOCLDWAIT;
	sig_masks[linux_signum] = nsa->sa_mask;
}

// Installs the Linux action for SIGCHLD, SIGTTOU or SIGTTIN: the one the application asked for. But Linux drops a
// SIGCHLD with the default action when it is sent, so while a kqueue filter counts them, the wrapper takes them.
// Another thread may change the action or the filters at the same time: the last one to install an action sees what
// the others left and installs that.
static int install_native_action(int linux_signum, struct linux_sigaction* old)
{
	bsd_sig_handler* handler;
	int flags, ret;
	sigset_t bsd_mask;
	bool watched;

	do
	{
		struct linux_sigaction sa;
		linux_sigset_t mask;

		handler = sig_handlers[linux_signum];
		flags = sig_flags[linux_signum];
		bsd_mask = sig_masks[linux_signum];
		watched = sigexc_kqueue_watched(linux_signum);

		sigset_bsd_to_linux(&bsd_mask, &mask);
		sa.sa_mask = mask;
		sa.sa_flags = sigflags_bsd_to_linux(flags) | LINUX_SA_RESTORER;
		sa.sa_restorer = sig_restorer;
		sa.sa_sigaction = (linux_sig_handler*) handler;
		if (handler != XNU_SIG_DFL && handler != XNU_SIG_IGN && handler != XNU_SIG_ERR)
			sa.sa_sigaction = &handler_linux_to_bsd_wrapper;

		if (watched && linux_signum == LINUX_SIGCHLD && handler != XNU_SIG_IGN)
		{
			sa.sa_sigaction = &handler_linux_to_bsd_wrapper;
			sa.sa_flags &= ~LINUX_SA_RESETHAND; // handler_linux_to_bsd() resets it, and the filter goes on counting
			if (handler == XNU_SIG_DFL)
				sa.sa_flags |= LINUX_SA_RESTART | LINUX_SA_ONSTACK;
		}

		ret = LINUX_SYSCALL(__NR_rt_sigaction, linux_signum, &sa, old, sizeof(sa.sa_mask));
		old = NULL;
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
	}
	while (ret >= 0 && (sig_handlers[linux_signum] != handler || sig_flags[linux_signum] != flags
			|| sig_masks[linux_signum] != bsd_mask || sigexc_kqueue_watched(linux_signum) != watched));
	return ret;
}

void sigaction_watch_changed(int linux_signum)
{
	struct linux_sigaction now;
	unsigned long long sigmask;

	if (linux_signum != LINUX_SIGCHLD)
		return;

	ksyn_block_signals(&sigmask);
	while (__atomic_exchange_n(&watch_change_lock, 1, __ATOMIC_SEQ_CST) != 0)
		LINUX_SYSCALL0(__NR_sched_yield);

	// An ignored SIGCHLD, which may come from before exec, stays ignored: Linux then reaps the children by itself.
	if (LINUX_SYSCALL(__NR_rt_sigaction, linux_signum, NULL, &now, sizeof(now.sa_mask)) == 0
			&& (bsd_sig_handler*) now.sa_sigaction != XNU_SIG_IGN)
		install_native_action(linux_signum, NULL);

	__atomic_store_n(&watch_change_lock, 0, __ATOMIC_SEQ_CST);
	ksyn_restore_signals(&sigmask);
}

static void handler_linux_to_bsd_wrapper(int linux_signum, struct linux_siginfo* info, void* ctxt) {
	// the mask the kernel applied for the application's handler
	linux_sigset_t mask;
	ksyn_block_signals(&mask);
	sigexc_kqueue_notify(linux_signum);
	if (sig_handlers[linux_signum] == XNU_SIG_DFL || sig_handlers[linux_signum] == XNU_SIG_IGN)
	{
		// taken only to be counted
		sigexc_count_unseen();
		return;
	}

	if (ctxt != NULL)
		sigexc_unpark_abandoned_altstack((struct linux_ucontext*) ctxt);
	sigexc_interrupt_enter(false);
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
