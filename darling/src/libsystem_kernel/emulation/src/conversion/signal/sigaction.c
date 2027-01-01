#include <darling/emulation/conversion/signal/sigaction.h>

#include <stddef.h>

#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/signal/duct_signals.h>
#include <darling/emulation/xnu_syscall/bsd/impl/signal/sigaction.h>
#include <darling/emulation/linux_premigration/signal/sigexc.h>

extern void* memset(void* dest, int v, __SIZE_TYPE__ len);
extern void* memcpy(void* dest, const void* src, __SIZE_TYPE__ len);

void handler_linux_to_bsd(int linux_signum, struct linux_siginfo *info, void *ctxt);
static void mcontext_bsd_to_linux(const struct bsd_mcontext *bm, struct linux_mcontext *lm);
static void ucontext_linux_to_bsd(const struct linux_ucontext *lc, struct bsd_ucontext *bc, struct bsd_mcontext *bm);

// The si_code a Darwin handler sees for a signal that arrived with si_code
// `code` from the Linux kernel.
//
// QUIRK: a signal sent by kill(), raise(), pthread_kill() or a timer reaches
// the handler with si_code 0, not SI_USER (0x10001) as <sys/signal.h> and
// POSIX describe. The same holds for SI_QUEUE, SI_TIMER and the other SI_*
// values, which the Darwin kernel never produces.
// Evidence: black-box observation, tier 2: macOS 10.14.4 (i386 and x86_64)
// and 26.7.3 (x86_64) all report si_code 0 to a SA_SIGINFO handler for
// kill(), raise(), pthread_kill(), setitimer() and alarm() (and for the
// SIGSEGV of a privileged instruction); and the XNU source in this
// repository sets si_code = 0 in these paths too.
// Test: siginfo-code.c, test_kill() and the other tests that send signals.
//
// So codes that say who sent the signal (zero or negative on Linux,
// SI_KERNEL) become 0. Fault and SIGCHLD/SIGIO codes keep their meaning but
// not always their number; those a Darwin program cannot tell apart become the
// "no information" code 0.
static int sicode_linux_to_bsd(int linux_signum, int code)
{
	if (code <= 0 || code == LINUX_SI_KERNEL)
		return 0;

	switch (linux_signum)
	{
		case LINUX_SIGILL:
			switch (code)
			{
				case LINUX_ILL_ILLOPC: return ILL_ILLOPC;
#if defined(__x86_64__) || defined(__i386__)
				// QUIRK: an undefined opcode (ud2) gives ILL_ILLOPC, where the Linux kernel reports
				// ILL_ILLOPN for every x86 #UD. Evidence: black-box observation, tier 2: macOS 10.14.4
				// and 26.7.3 (x86_64) report SIGILL with si_code ILL_ILLOPC and si_addr at the ud2.
				// Test: siginfo-code.c, test_ud2().
				case LINUX_ILL_ILLOPN: return ILL_ILLOPC;
#else
				case LINUX_ILL_ILLOPN: return ILL_ILLOPN;
#endif
				case LINUX_ILL_ILLADR: return ILL_ILLADR;
				case LINUX_ILL_ILLTRP: return ILL_ILLTRP;
				case LINUX_ILL_PRVOPC: return ILL_PRVOPC;
				case LINUX_ILL_PRVREG: return ILL_PRVREG;
				case LINUX_ILL_COPROC: return ILL_COPROC;
				case LINUX_ILL_BADSTK: return ILL_BADSTK;
			}
			return 0;
		case LINUX_SIGFPE:
			switch (code)
			{
				case LINUX_FPE_INTDIV: return FPE_INTDIV;
				case LINUX_FPE_INTOVF: return FPE_INTOVF;
				case LINUX_FPE_FLTDIV: return FPE_FLTDIV;
				case LINUX_FPE_FLTOVF: return FPE_FLTOVF;
				case LINUX_FPE_FLTUND: return FPE_FLTUND;
				case LINUX_FPE_FLTRES: return FPE_FLTRES;
				case LINUX_FPE_FLTINV: return FPE_FLTINV;
				case LINUX_FPE_FLTSUB: return FPE_FLTSUB;
			}
			return 0;
		// The codes below are numbered alike on both systems.
		case LINUX_SIGSEGV:
			return code <= SEGV_ACCERR ? code : 0;
		case LINUX_SIGBUS:
			return code <= BUS_OBJERR ? code : 0;
		case LINUX_SIGTRAP:
			return code <= TRAP_TRACE ? code : 0;
		case LINUX_SIGCHLD:
			return code <= CLD_CONTINUED ? code : 0;
		case LINUX_SIGIO:
			return code <= POLL_HUP ? code : 0;
	}
	return 0;
}

// Whether a signal with this Linux si_code reports a fault: the address of the access or instruction is in
// si_addr, and there is no sender.
static int is_fault(int linux_signum, int code)
{
	if (code <= 0 || code == LINUX_SI_KERNEL)
		return 0;
	return linux_signum == LINUX_SIGILL || linux_signum == LINUX_SIGFPE || linux_signum == LINUX_SIGSEGV
		|| linux_signum == LINUX_SIGBUS || linux_signum == LINUX_SIGTRAP;
}

// The siginfo a Darwin handler gets for one the Linux kernel delivered. The Linux siginfo is a union whose
// layout depends on the signal and si_code (asm-generic/siginfo.h): only the fields of that layout are read.
static void siginfo_linux_to_bsd(int linux_signum, const struct linux_siginfo* info, const struct linux_ucontext* lc,
	struct bsd_siginfo* binfo)
{
	const int code = info->si_code;

	memset(binfo, 0, sizeof(*binfo));
	binfo->si_signo = signum_linux_to_bsd(info->si_signo);
	binfo->si_errno = errno_linux_to_bsd(info->si_errno);
	binfo->si_code = sicode_linux_to_bsd(linux_signum, code);

	if (is_fault(linux_signum, code))
	{
		binfo->si_addr = (void*) info->si_addr;
	}
	else if (linux_signum == LINUX_SIGCHLD && code > 0 && code != LINUX_SI_KERNEL)
	{
		binfo->si_pid = info->si_pid;
		binfo->si_uid = info->si_uid;
		// the exit status for CLD_EXITED, otherwise the signal that killed, stopped or continued the child
		binfo->si_status = (code == CLD_EXITED) ? info->si_status : signum_linux_to_bsd(info->si_status);
	}
	else if (linux_signum == LINUX_SIGIO && code > 0 && code != LINUX_SI_KERNEL)
	{
		// si_band is the first member of this layout, where si_addr is in the others
		binfo->si_band = (long) info->si_addr;
	}
#if defined(__x86_64__) || defined(__i386__)
	else if (linux_signum == LINUX_SIGTRAP && code == LINUX_SI_KERNEL)
	{
		// QUIRK: a breakpoint instruction (int3) gives SIGTRAP with si_code TRAP_BRKPT and si_addr the address
		// after it, where the Linux kernel reports SI_KERNEL and no address. Evidence: black-box observation,
		// tier 2: macOS 10.14.4 and 26.7.3 (x86_64). Test: siginfo-code.c, test_int3().
		binfo->si_code = TRAP_BRKPT;
		if (lc != NULL)
		{
#if defined(__x86_64__)
			binfo->si_addr = (void*) (unsigned long) lc->uc_mcontext.gregs.rip;
#else
			binfo->si_addr = (void*) (unsigned long) lc->uc_mcontext.gregs.eip;
#endif
		}
	}
#endif
	else
	{
		// sent by a process (kill, tgkill, sigqueue) or by the kernel (timers, SI_KERNEL)
		if (code != LINUX_SI_KERNEL && code != LINUX_SI_TIMER)
		{
			binfo->si_pid = info->si_pid;
			binfo->si_uid = info->si_uid;
		}
		if (code < 0 && code != LINUX_SI_TKILL)
			binfo->si_val_ptr = (void*) info->si_value;
		// QUIRK: a signal that a process or a timer sends carries its own number in si_status; one the kernel
		// raises for a fault without a fault code (a privileged instruction) carries 0. Evidence: black-box
		// observation, tier 2: macOS 10.14.4 and 26.7.3 (x86_64) report si_status 30 for kill(), raise() and
		// pthread_kill() of SIGUSR1, 14 for setitimer() and alarm(), and 0 for the SIGSEGV of hlt.
		// Test: siginfo-code.c, test_kill() and test_itimer().
		if (!(code == LINUX_SI_KERNEL && (linux_signum == LINUX_SIGILL || linux_signum == LINUX_SIGFPE
				|| linux_signum == LINUX_SIGSEGV || linux_signum == LINUX_SIGBUS || linux_signum == LINUX_SIGTRAP)))
			binfo->si_status = signum_linux_to_bsd(linux_signum);
	}
}

void handler_linux_to_bsd(int linux_signum, struct linux_siginfo* info, void* ctxt)
{
	int bsd_signum;
	struct bsd_siginfo binfo;
	struct linux_ucontext* lc = (struct linux_ucontext*) ctxt;
	struct bsd_ucontext bc;

	bsd_signum = signum_linux_to_bsd(linux_signum);

	if (info)
		siginfo_linux_to_bsd(linux_signum, info, lc, &binfo);

	if (lc != NULL)
	{
		ucontext_linux_to_bsd(lc, &bc, (struct bsd_mcontext*) __builtin_alloca(sizeof(struct bsd_mcontext)));
#if !defined(__aarch64__) && !defined(__arm64__) && !defined(__ppc__)
		// On x86 the Linux context has no fault address; the exception state
		// carries the address of the faulting access, as siginfo does.
		if (info && (linux_signum == LINUX_SIGSEGV || linux_signum == LINUX_SIGBUS))
			bc.uc_mcontext->es.faultvaddr = (unsigned long)info->si_addr;
#endif
		if (lc->uc_link != 0)
		{
			struct bsd_ucontext* bc_link = (struct bsd_ucontext*) __builtin_alloca(sizeof(struct bsd_ucontext));
			
			ucontext_linux_to_bsd((const struct linux_ucontext*) lc->uc_link, bc_link, (struct bsd_mcontext*) __builtin_alloca(sizeof(struct bsd_mcontext)));
			
			bc.uc_link = bc_link;
			bc_link->uc_link = NULL;
		}
	}
		
	// __simple_printf("Handling signal %d\n", linux_signum);

	bsd_sig_handler* handler = sig_handlers[linux_signum];
	// sig_flags holds the Darwin flags given to sigaction(). As in XNU (bsd/kern/kern_sig.c, postsig()),
	// SIGILL and SIGTRAP are never reset, and the reset also drops SA_SIGINFO and SA_NODEFER.
	if ((sig_flags[linux_signum] & BSD_SA_RESETHAND)
			&& linux_signum != LINUX_SIGILL && linux_signum != LINUX_SIGTRAP)
	{
		sig_flags[linux_signum] &= ~(BSD_SA_SIGINFO | BSD_SA_NODEFER);
		sigexc_set_disposition(linux_signum, false, 0);
		// SIG_DFL, also for the signals whose default action is to ignore them
		sig_handlers[linux_signum] = NULL;
	}

	handler(bsd_signum, info ? &binfo : NULL, (lc != NULL) ? &bc : NULL);

	if (lc != NULL)
	{
		mcontext_bsd_to_linux(bc.uc_mcontext, &lc->uc_mcontext);

		// the mask the thread goes on with, without the signals Darwin does not have
		linux_sigset_t uc_sigmask;
		sigset_bsd_to_linux(&bc.uc_sigmask, &uc_sigmask);
		lc->uc_sigmask = (lc->uc_sigmask & ~0x7fffffffull) | uc_sigmask;
	}
	
	// __simple_printf("Signal handled\n");
}

static void ucontext_linux_to_bsd(const struct linux_ucontext* lc, struct bsd_ucontext* bc, struct bsd_mcontext* bm)
{
	bc->uc_onstack = 1;
	bc->uc_mcsize = sizeof(struct bsd_mcontext);
	bc->uc_mcontext = bm;
	
	const linux_sigset_t uc_sigmask = lc->uc_sigmask;
	sigset_linux_to_bsd(&uc_sigmask, &bc->uc_sigmask);
	
	bc->uc_stack.ss_flags = ((lc->uc_stack.ss_flags & LINUX_SS_ONSTACK) ? BSD_SS_ONSTACK : 0)
		| ((lc->uc_stack.ss_flags & LINUX_SS_DISABLE) ? BSD_SS_DISABLE : 0);
	bc->uc_stack.ss_size = lc->uc_stack.ss_size;
	bc->uc_stack.ss_sp = (void*) lc->uc_stack.ss_sp;
	
#if defined(__ppc__)
	// the backend's frame holds the Darwin states already (sigaction.h)
	memcpy(&bm->es, &lc->uc_mcontext.es, sizeof(bm->es));
	memcpy(&bm->ss, &lc->uc_mcontext.gregs, sizeof(bm->ss));
	memcpy(&bm->fs, &lc->uc_mcontext.fs, sizeof(bm->fs));
	memcpy(&bm->vs, &lc->uc_mcontext.vs, sizeof(bm->vs));
	// As XNU: the size of the context tells the handler whether the interrupted code has used AltiVec
	if (!(lc->uc_flags & LINUX_PPC_UC_VECTORS))
		bc->uc_mcsize -= sizeof(bm->vs);
#elif defined(__aarch64__) || defined(__arm64__)
	bm->es.faultvaddr = lc->uc_mcontext.gregs.fault_address;
	bm->es.err = 0;
	bm->es.trapno = 0;

	for (int i = 0; i < 29; i++)
		bm->ss.x[i] = lc->uc_mcontext.gregs.regs[i];
	bm->ss.fp = lc->uc_mcontext.gregs.regs[29];
	bm->ss.lr = lc->uc_mcontext.gregs.regs[30];
	bm->ss.sp = lc->uc_mcontext.gregs.sp;
	bm->ss.pc = lc->uc_mcontext.gregs.pc;
	bm->ss.cpsr = (unsigned int)lc->uc_mcontext.gregs.pstate;
	bm->ss._pad = 0;

	memset(&bm->fs, 0, sizeof(bm->fs));
	const unsigned char* reserved = lc->uc_mcontext.__reserved;
	const unsigned char* end = reserved + sizeof(lc->uc_mcontext.__reserved);
	const struct linux_aarch64_ctx* ctx = (const struct linux_aarch64_ctx*)reserved;
	while ((const unsigned char*)ctx + sizeof(*ctx) <= end && ctx->magic != 0)
	{
		if (ctx->magic == 0x46508001 /* FPSIMD_MAGIC */)
		{
			const struct linux_fpsimd_context* fpsimd = (const struct linux_fpsimd_context*)ctx;
			if ((const unsigned char*)fpsimd + sizeof(*fpsimd) <= end)
			{
				bm->fs.fpsr = fpsimd->fpsr;
				bm->fs.fpcr = fpsimd->fpcr;
				memcpy(bm->fs.v, fpsimd->vregs, sizeof(bm->fs.v));
			}
			break;
		}
		if (ctx->size == 0)
			break;
		ctx = (const struct linux_aarch64_ctx*)((const unsigned char*)ctx + ctx->size);
	}
#else
	bm->es.trapno = lc->uc_mcontext.gregs.trapno;
	bm->es.cpu = 0;
	bm->es.err = lc->uc_mcontext.gregs.err;
#ifdef __x86_64__
	bm->es.faultvaddr = lc->uc_mcontext.gregs.rip;
#else
	bm->es.faultvaddr = lc->uc_mcontext.gregs.eip;
#endif

#define copyreg(__name) bm->ss.__name = lc->uc_mcontext.gregs.__name

#ifdef __x86_64__
	copyreg(rax); copyreg(rbx); copyreg(rcx); copyreg(rdx); copyreg(rdi); copyreg(rsi);
	copyreg(rbp); copyreg(rsp); copyreg(r8); copyreg(r9); copyreg(r10);
	copyreg(r11); copyreg(r12); copyreg(r13); copyreg(r14); copyreg(r15); copyreg(rip);
	copyreg(cs); copyreg(fs); copyreg(gs);
	bm->ss.rflags = lc->uc_mcontext.gregs.efl;

	if (lc->uc_mcontext.fpregs == NULL)
	{
		memset(&bm->fs, 0, sizeof(bm->fs));
	}
	else
	{
		const linux_fpregset_t fx = lc->uc_mcontext.fpregs;
		memset(&bm->fs, 0, sizeof(bm->fs));
		bm->fs.fpu_fcw = (short)fx->cwd;
		bm->fs.fpu_fsw = (short)fx->swd;
		bm->fs.fpu_ftw = (unsigned char)fx->ftw;
		bm->fs.fpu_fop = fx->fop;
		bm->fs.fpu_ip = (unsigned int)fx->rip;
		bm->fs.fpu_dp = (unsigned int)fx->rdp;
		bm->fs.fpu_mxcsr = fx->mxcsr;
		bm->fs.fpu_mxcsrmask = fx->mxcr_mask;
		memcpy(bm->fs.fpu_stmm, fx->_st, 128);
		memcpy(bm->fs.fpu_xmm, fx->_xmm, 256);
	}
#elif defined(__i386__)
	copyreg(eax); copyreg(ebx); copyreg(ecx); copyreg(edx); copyreg(edi); copyreg(esi);
	copyreg(ebp); copyreg(esp);
	copyreg(eip); copyreg(cs); copyreg(ds); copyreg(es); copyreg(fs); copyreg(gs);
	bm->ss.eflags = lc->uc_mcontext.gregs.efl;
	bm->ss.ss = 0;
	memset(&bm->fs, 0, sizeof(bm->fs));
#endif
#endif /* __aarch64__ || __arm64__ */

#undef copyreg
}

static void mcontext_bsd_to_linux(const struct bsd_mcontext* bm, struct linux_mcontext* lm)
{
#if defined(__ppc__)
	memcpy(&lm->gregs, &bm->ss, sizeof(lm->gregs));
	memcpy(&lm->fs, &bm->fs, sizeof(lm->fs));
	memcpy(&lm->vs, &bm->vs, sizeof(lm->vs));
#elif defined(__aarch64__) || defined(__arm64__)
	for (int i = 0; i < 29; i++)
		lm->gregs.regs[i] = bm->ss.x[i];
	lm->gregs.regs[29] = bm->ss.fp;
	lm->gregs.regs[30] = bm->ss.lr;
	lm->gregs.sp = bm->ss.sp;
	lm->gregs.pc = bm->ss.pc;
	lm->gregs.pstate = bm->ss.cpsr;

	unsigned char* reserved = lm->__reserved;
	unsigned char* end = reserved + sizeof(lm->__reserved);
	struct linux_aarch64_ctx* ctx = (struct linux_aarch64_ctx*)reserved;
	while ((unsigned char*)ctx + sizeof(*ctx) <= end && ctx->magic != 0)
	{
		if (ctx->magic == 0x46508001 /* FPSIMD_MAGIC */)
		{
			struct linux_fpsimd_context* fpsimd = (struct linux_fpsimd_context*)ctx;
			if ((unsigned char*)fpsimd + sizeof(*fpsimd) <= end)
			{
				fpsimd->fpsr = bm->fs.fpsr;
				fpsimd->fpcr = bm->fs.fpcr;
				memcpy(fpsimd->vregs, bm->fs.v, sizeof(bm->fs.v));
			}
			break;
		}
		if (ctx->size == 0)
			break;
		ctx = (struct linux_aarch64_ctx*)((unsigned char*)ctx + ctx->size);
	}
#else
#define copyreg(__name) lm->gregs.__name = bm->ss.__name

#ifdef __x86_64__
	copyreg(rax); copyreg(rbx); copyreg(rcx); copyreg(rdx); copyreg(rdi); copyreg(rsi);
	copyreg(rbp); copyreg(rsp); copyreg(r8); copyreg(r9); copyreg(r10);
	copyreg(r11); copyreg(r12); copyreg(r13); copyreg(r14); copyreg(r15); copyreg(rip);
	copyreg(cs); copyreg(fs); copyreg(gs);
	lm->gregs.efl = bm->ss.rflags;

	if (lm->fpregs != NULL)
	{
		linux_fpregset_t fx = lm->fpregs;
		fx->cwd = (unsigned short)bm->fs.fpu_fcw;
		fx->swd = (unsigned short)bm->fs.fpu_fsw;
		fx->ftw = bm->fs.fpu_ftw;
		fx->fop = bm->fs.fpu_fop;
		fx->rip = bm->fs.fpu_ip;
		fx->rdp = bm->fs.fpu_dp;
		fx->mxcsr = bm->fs.fpu_mxcsr;
		fx->mxcr_mask = bm->fs.fpu_mxcsrmask;
		memcpy(fx->_st, bm->fs.fpu_stmm, 128);
		memcpy(fx->_xmm, bm->fs.fpu_xmm, 256);
	}
#elif defined(__i386__)
	copyreg(eax); copyreg(ebx); copyreg(ecx); copyreg(edx); copyreg(edi); copyreg(esi);
	copyreg(ebp); copyreg(esp);
	copyreg(eip); copyreg(cs); copyreg(ds); copyreg(es); copyreg(fs); copyreg(gs);
	lm->gregs.efl = bm->ss.eflags;
#endif
#endif /* __aarch64__ || __arm64__ */

#undef copyreg
}
