// Which signals are blocked while a signal handler runs, and afterwards: the ones that were blocked when the signal
// came, those of sa_mask, and the signal itself unless SA_NODEFER is set. Where the mask came with sigsuspend() or
// pselect(), the first of these are the ones of that mask. uc_sigmask is the mask the thread goes on with.
//
// Each case records, for every handler, the signal, the thread's mask, the pending signals and uc_sigmask, and then
// the mask and the pending signals after it. The expected text is what macOS gives. Every case runs a second time
// with the handlers on an alternate stack.
//
// Build: clang -o handler-signal-mask handler-signal-mask.c
// Run without arguments. Exits with 0 if every check passed.
#include <errno.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/ucontext.h>
#include <sys/wait.h>
#include <unistd.h>

static const struct { int number; const char* name; } signals[] = {
	{ SIGHUP, "HUP" }, { SIGUSR1, "USR1" }, { SIGUSR2, "USR2" }, { SIGWINCH, "WINCH" }, { SIGCHLD, "CHLD" },
	{ SIGTERM, "TERM" }, { SIGSEGV, "SEGV" },
};
#define SIGNALS (sizeof(signals) / sizeof(signals[0]))

static char* record; // shared with the child that runs a case
static int extra_flags;
static sigjmp_buf jump;
static int depth;

static enum { PLAIN, RAISE_WINCH, RAISE_AGAIN, RAISE_HUP, JUMP, UNBLOCK_ALL, UNBLOCK_IN_CONTEXT } in_handler;

static void add(const char* text)
{
	strcat(record, text);
}

static void add_set(const char* what, const sigset_t* set)
{
	const char* separator = "";

	add(what);
	add("{");
	for (int i = 0; i < SIGNALS; i++)
	{
		if (!sigismember(set, signals[i].number))
			continue;
		add(separator);
		add(signals[i].name);
		separator = ",";
	}
	add("}");
}

static void add_mask(const char* what)
{
	sigset_t set;
	sigprocmask(SIG_BLOCK, NULL, &set);
	add_set(what, &set);
}

static void add_pending(void)
{
	sigset_t set;
	sigpending(&set);
	add_set(" pending", &set);
}

static void handler(int number, siginfo_t* info, void* context)
{
	ucontext_t* uc = context;
	sigset_t none;

	sigemptyset(&none);
	add(" [");
	for (int i = 0; i < SIGNALS; i++)
		if (signals[i].number == number)
			add(signals[i].name);
	add_mask(" ");
	add_pending();
	add_set(" context", &uc->uc_sigmask);

	depth++;
	if (in_handler == RAISE_WINCH && number == SIGUSR2)
		raise(SIGWINCH);
	if (in_handler == RAISE_AGAIN && depth < 3)
		raise(SIGUSR2);
	if (in_handler == RAISE_HUP && number == SIGUSR2)
	{
		raise(SIGHUP);
		add_pending();
	}
	if (in_handler == JUMP)
	{
		add(" jump]");
		in_handler = PLAIN;
		siglongjmp(jump, 1);
	}
	if (in_handler == UNBLOCK_ALL)
	{
		sigprocmask(SIG_SETMASK, &none, NULL);
		add_mask(" changed");
	}
	if (in_handler == UNBLOCK_IN_CONTEXT)
		uc->uc_sigmask = none;
	depth--;
	add("]");
}

static void set_action(int number, int flags, int also_blocked)
{
	struct sigaction action = { .sa_sigaction = handler, .sa_flags = SA_SIGINFO | extra_flags | flags };

	sigemptyset(&action.sa_mask);
	if (also_blocked)
		sigaddset(&action.sa_mask, also_blocked);
	sigaction(number, &action, NULL);
}

static void block(int number)
{
	sigset_t set;

	sigemptyset(&set);
	sigaddset(&set, number);
	sigprocmask(SIG_BLOCK, &set, NULL);
}

static void blocked_and_pending(void)
{
	block(SIGUSR1);
	raise(SIGUSR1);
	raise(SIGUSR2);
}

static void nested(void)
{
	in_handler = RAISE_WINCH;
	blocked_and_pending();
}

static void nodefer(void)
{
	in_handler = RAISE_AGAIN;
	set_action(SIGUSR2, SA_NODEFER, 0);
	block(SIGUSR1);
	raise(SIGUSR2);
}

static void action_mask(void)
{
	in_handler = RAISE_HUP;
	set_action(SIGUSR2, 0, SIGHUP);
	block(SIGUSR1);
	raise(SIGUSR2);
}

static void jump_out(int save_mask)
{
	in_handler = JUMP;
	block(SIGUSR1);
	if (!sigsetjmp(jump, save_mask))
		raise(SIGUSR2);
	add_mask(" jumped");
	raise(SIGUSR2);
}

static void jump_mask_saved(void)
{
	jump_out(1);
}

static void jump_mask_not_saved(void)
{
	jump_out(0);
}

static void handler_unblocks(void)
{
	in_handler = UNBLOCK_ALL;
	blocked_and_pending();
}

static void handler_changes_context(void)
{
	in_handler = UNBLOCK_IN_CONTEXT;
	block(SIGUSR1);
	raise(SIGUSR2);
}

// USR1, USR2 and TERM are pending, and the call waits with a mask of TERM and WINCH.
static sigset_t wait_mask(void)
{
	static const int pending[] = { SIGUSR1, SIGUSR2, SIGTERM };
	sigset_t mask;

	for (int i = 0; i < 3; i++)
	{
		block(pending[i]);
		raise(pending[i]);
	}
	sigemptyset(&mask);
	sigaddset(&mask, SIGWINCH);
	sigaddset(&mask, SIGTERM);
	return mask;
}

static void in_sigsuspend(void)
{
	sigset_t mask = wait_mask();
	sigsuspend(&mask);
}

static void in_pselect(void)
{
	sigset_t mask = wait_mask();
	struct timespec second = { 1, 0 };

	if (pselect(0, NULL, NULL, NULL, &second, &mask) == -1 && errno == EINTR)
		add(" EINTR");
}

static void child_signal(void)
{
	block(SIGUSR1);
	raise(SIGUSR1);
	raise(SIGCHLD);
}

static void fault(void)
{
	static int* volatile nowhere;

	in_handler = JUMP;
	block(SIGUSR1);
	raise(SIGUSR1);
	if (!sigsetjmp(jump, 1))
		*nowhere = 1;
	add_mask(" jumped");
}

static const struct { const char* name; void (*run)(void); const char* expected; } cases[] = {
	{ "a blocked signal is pending", blocked_and_pending,
		" [USR2 {USR1,USR2} pending{USR1} context{USR1}] after{USR1} pending{USR1}" },
	{ "a handler interrupts another", nested,
		" [USR2 {USR1,USR2} pending{USR1} context{USR1}"
		" [WINCH {USR1,USR2,WINCH} pending{USR1} context{USR1,USR2}]] after{USR1} pending{USR1}" },
	{ "SA_NODEFER", nodefer,
		" [USR2 {USR1} pending{} context{USR1} [USR2 {USR1} pending{} context{USR1}"
		" [USR2 {USR1} pending{} context{USR1}]]] after{USR1} pending{}" },
	{ "sa_mask", action_mask,
		" [USR2 {HUP,USR1,USR2} pending{} context{USR1} pending{HUP}]"
		" [HUP {HUP,USR1} pending{} context{USR1}] after{USR1} pending{}" },
	{ "siglongjmp() with the mask", jump_mask_saved,
		" [USR2 {USR1,USR2} pending{} context{USR1} jump] jumped{USR1}"
		" [USR2 {USR1,USR2} pending{} context{USR1}] after{USR1} pending{}" },
	{ "siglongjmp() without the mask", jump_mask_not_saved,
		" [USR2 {USR1,USR2} pending{} context{USR1} jump] jumped{USR1,USR2} after{USR1,USR2} pending{USR2}" },
	{ "the handler unblocks all signals", handler_unblocks,
		" [USR2 {USR1,USR2} pending{USR1} context{USR1} [USR1 {USR1} pending{} context{} changed{}] changed{}]"
		" after{USR1} pending{}" },
	{ "the handler changes uc_sigmask", handler_changes_context,
		" [USR2 {USR1,USR2} pending{} context{USR1}] after{} pending{}" },
	{ "sigsuspend()", in_sigsuspend,
		" [USR2 {USR1,USR2,WINCH,TERM} pending{TERM} context{USR1,WINCH,TERM}]"
		" [USR1 {USR1,WINCH,TERM} pending{TERM} context{USR1,USR2,TERM}] after{USR1,USR2,TERM} pending{TERM}" },
	{ "pselect()", in_pselect,
		" [USR2 {USR1,USR2,WINCH,TERM} pending{TERM} context{USR1,WINCH,TERM}]"
		" [USR1 {USR1,WINCH,TERM} pending{TERM} context{USR1,USR2,TERM}] EINTR after{USR1,USR2,TERM} pending{TERM}" },
	{ "SIGCHLD", child_signal,
		" [CHLD {USR1,CHLD} pending{USR1} context{USR1}] after{USR1} pending{USR1}" },
	{ "a fault", fault,
		" [SEGV {USR1,SEGV} pending{USR1} context{USR1} jump] jumped{USR1} after{USR1} pending{USR1}" },
};

static void run_child(int number)
{
	static char stack[128 * 1024];
	stack_t alternate = { .ss_sp = stack, .ss_size = sizeof(stack) };

	alarm(5);
	if (extra_flags & SA_ONSTACK)
		sigaltstack(&alternate, NULL);
	for (int i = 0; i < SIGNALS; i++)
		set_action(signals[i].number, 0, 0);
	cases[number].run();
	add_mask(" after");
	add_pending();
	_exit(0);
}

int main(void)
{
	int failures = 0;

	record = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
	for (int i = 0; i < 2 * sizeof(cases) / sizeof(cases[0]); i++)
	{
		int number = i / 2, status = 0;

		extra_flags = i % 2 ? SA_ONSTACK : 0;
		record[0] = 0;
		pid_t child = fork();
		if (child == 0)
			run_child(number);
		waitpid(child, &status, 0);

		int ok = status == 0 && strcmp(record, cases[number].expected) == 0;
		printf("%s: %s%s\n", ok ? "ok" : "FAIL", cases[number].name, i % 2 ? ", alternate stack" : "");
		if (!ok)
			printf("  expected%s\n  got     %s (status %#x)\n", cases[number].expected, record, status);
		failures += !ok;
	}

	printf(failures ? "%d checks FAILED\n" : "all checks passed\n", failures);
	return failures != 0;
}
