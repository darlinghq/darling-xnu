// SIGINFO, which has no Linux counterpart of its own: its handler runs, and the signal is seen in signal masks, by
// sigpending() and by sigwait(). Its default action is to do nothing.
//
// Build: clang -o siginfo-handler siginfo-handler.c
// Run without arguments. Exits with 0 if every check passed.
#include <signal.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
static volatile int handled, number, sender;

static void check(int ok, const char* what)
{
	printf("%s: %s\n", ok ? "ok" : "FAIL", what);
	fflush(stdout);
	failures += !ok;
}

static void handler(int signum, siginfo_t* info, void* context)
{
	handled++;
	number = signum == info->si_signo ? signum : -1;
	sender = info->si_pid;
}

int main(void)
{
	struct sigaction action = { .sa_sigaction = handler, .sa_flags = SA_SIGINFO }, old;
	sigset_t set, seen;
	int status = -1, got = 0;

	alarm(10); // ends the test if sigwait() misses the signal
	check(kill(getpid(), SIGINFO) == 0, "the default action does nothing");

	sigaction(SIGINFO, &action, NULL);
	kill(getpid(), SIGINFO);
	check(handled == 1 && number == SIGINFO && sender == getpid(), "kill() runs the handler");

	pid_t child = fork();
	if (child == 0)
		_exit(kill(getppid(), SIGINFO) != 0);
	while (waitpid(child, &status, 0) < 0)
		;
	check(status == 0 && handled == 2 && sender == child, "so does the signal of another process");

	sigaction(SIGINFO, NULL, &old);
	check(old.sa_sigaction == handler, "sigaction() reports the handler");

	sigemptyset(&set);
	sigaddset(&set, SIGINFO);
	sigprocmask(SIG_BLOCK, &set, NULL);
	sigprocmask(SIG_BLOCK, NULL, &seen);
	check(sigismember(&seen, SIGINFO), "sigprocmask() reports it as blocked");

	kill(getpid(), SIGINFO);
	sigpending(&seen);
	check(sigismember(&seen, SIGINFO) && handled == 2, "sigpending() reports it while it is blocked");
	sigwait(&set, &got);
	check(got == SIGINFO && handled == 2, "sigwait() returns it");

	kill(getpid(), SIGINFO);
	sigprocmask(SIG_UNBLOCK, &set, NULL);
	check(handled == 3, "the handler runs once it is unblocked");

	signal(SIGINFO, SIG_IGN);
	kill(getpid(), SIGINFO);
	check(handled == 3, "SIG_IGN ignores it");

	printf(failures ? "%d checks FAILED\n" : "all checks passed\n", failures);
	return failures != 0;
}
