// A kqueue signal filter counts every signal sent to the process, whatever takes it: a handler, sigwait(), or
// nothing at all, as with SIGCHLD and its default action. The filter does not change the action of the signal.
//
// Build: clang -o signal-filter-count signal-filter-count.c
// Run without arguments. Exits with 0 if every check passed.

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/event.h>
#include <sys/wait.h>

extern char** environ;
static int failures;
static volatile int handled;

#define CHECK(cond, ...) do { \
		int ok_ = !!(cond); \
		printf("%s: ", ok_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); \
		fflush(stdout); \
		failures += !ok_; \
	} while (0)

static void handler(int sig)
{
	handled++;
}

static void set_action(int sig, void (*action)(int), int flags)
{
	struct sigaction sa = { .sa_handler = action, .sa_flags = flags };
	sigaction(sig, &sa, NULL);
}

static int reported_action(void (*action)(int))
{
	struct sigaction sa;
	return sigaction(SIGCHLD, NULL, &sa) == 0 && sa.sa_handler == action;
}

static int change_filter(int kq, int sig, int flags)
{
	struct kevent change;
	EV_SET(&change, sig, EVFILT_SIGNAL, flags, 0, 0, NULL);
	return kevent(kq, &change, 1, NULL, 0, NULL);
}

static int filter_signal;

// The thread that adds the filter plays no part in taking the signals.
static void* add_filter(void* arg)
{
	int kq = kqueue();
	change_filter(kq, filter_signal, EV_ADD);
	return (void*)(intptr_t) kq;
}

static int new_filter(int sig)
{
	pthread_t thread;
	void* kq;
	filter_signal = sig;
	pthread_create(&thread, NULL, add_filter, NULL);
	pthread_join(thread, &kq);
	return (int)(intptr_t) kq;
}

static long counted(int kq)
{
	struct kevent event;
	struct timespec wait = { 0, 50 * 1000000 };
	return kevent(kq, NULL, 0, &event, 1, &wait) == 1 ? event.data : 0;
}

static void run_children(int count)
{
	while (count--)
	{
		pid_t pid = fork();
		if (pid == 0)
			_exit(0);
		waitpid(pid, NULL, 0);
	}
}

// Whether the kernel under Darling has a handler for SIGCHLD; -1 where there is no such thing to look at.
static int kernel_catches_sigchld(void)
{
	char line[256];
	int result = -1;
	FILE* status = fopen("/Volumes/SystemRoot/proc/self/status", "r");
	if (status == NULL)
		return -1;
	while (fgets(line, sizeof(line), status))
	{
		if (strncmp(line, "SigCgt:", 7) == 0)
			result = (strtoull(line + 7, NULL, 16) >> 16) & 1; // Linux's SIGCHLD is 17
	}
	fclose(status);
	return result;
}

static int exec_child(void)
{
	return reported_action(SIG_DFL) && kernel_catches_sigchld() != 1 ? 0 : 1;
}

static void* wait_for_signal(void* arg)
{
	sigset_t set;
	int sig = 0;
	sigemptyset(&set);
	sigaddset(&set, SIGUSR2);
	sigwait(&set, &sig);
	return (void*)(intptr_t) sig;
}

int main(int argc, char** argv)
{
	int status;
	pid_t pid;
	pthread_t thread;
	long count;

	if (argc > 1)
		return exec_child();

	// taken by a handler
	const int handled_signals[] = { SIGUSR1, SIGCHLD, SIGTTOU, SIGTTIN };
	for (int i = 0; i < 4; i++)
	{
		int kq = new_filter(handled_signals[i]);
		set_action(handled_signals[i], handler, 0);
		handled = 0;
		for (int n = 0; n < 5; n++)
			kill(getpid(), handled_signals[i]);
		count = counted(kq);
		CHECK(handled == 5 && count == 5, "signal %d with a handler: 5 sent, %d handled, %ld counted",
			handled_signals[i], handled, count);
		set_action(handled_signals[i], SIG_DFL, 0);
		close(kq);
	}

	// taken by sigwait()
	sigset_t set, old;
	sigemptyset(&set);
	sigaddset(&set, SIGUSR2);
	sigprocmask(SIG_BLOCK, &set, &old);
	int waited = 0, usr2 = new_filter(SIGUSR2);
	for (int n = 0; n < 5; n++)
	{
		void* sig;
		pthread_create(&thread, NULL, wait_for_signal, NULL);
		usleep(50000);
		kill(getpid(), SIGUSR2);
		pthread_join(thread, &sig);
		waited += (intptr_t) sig == SIGUSR2;
	}
	count = counted(usr2);
	CHECK(waited == 5 && count == 5, "sigwait(): 5 sent, %d taken, %ld counted", waited, count);
	close(usr2);
	sigprocmask(SIG_SETMASK, &old, NULL);

	// SIGCHLD with its default action
	int kq = new_filter(SIGCHLD);
	CHECK(reported_action(SIG_DFL), "sigaction() reports SIG_DFL while a filter counts SIGCHLD");
	run_children(3);
	count = counted(kq);
	CHECK(count == 3, "SIGCHLD, default action: 3 children, %ld counted", count);

	pid = fork();
	if (pid == 0)
	{
		int dfl = reported_action(SIG_DFL) && kernel_catches_sigchld() != 1;
		run_children(2);
		_exit(!dfl);
	}
	waitpid(pid, &status, 0);
	count = counted(kq);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0 && count == 1,
		"a forked child has SIG_DFL, and its own children are not counted here (%ld counted)", count);

	pid = fork();
	if (pid == 0)
	{
		execl(argv[0], argv[0], "exec", NULL);
		_exit(2);
	}
	waitpid(pid, &status, 0);
	CHECK(status == 0, "SIG_DFL after exec");
	char* args[] = { argv[0], "exec", NULL };
	status = posix_spawn(&pid, argv[0], NULL, NULL, args, environ);
	if (status == 0)
		waitpid(pid, &status, 0);
	CHECK(status == 0, "SIG_DFL after posix_spawn()");
	counted(kq);

	// the action changes while the filter counts
	set_action(SIGCHLD, handler, SA_RESETHAND);
	handled = 0;
	kill(getpid(), SIGCHLD);
	kill(getpid(), SIGCHLD);
	count = counted(kq);
	CHECK(handled == 1 && count == 2 && reported_action(SIG_DFL),
		"SA_RESETHAND: 2 sent, %d handled, %ld counted", handled, count);

	set_action(SIGCHLD, SIG_DFL, SA_NOCLDWAIT);
	pid = fork();
	if (pid == 0)
		_exit(0);
	CHECK(waitpid(pid, NULL, 0) == -1 && errno == ECHILD, "SA_NOCLDWAIT: the child is reaped by itself");
	set_action(SIGCHLD, SIG_IGN, 0);
	pid = fork();
	if (pid == 0)
		_exit(0);
	CHECK(waitpid(pid, NULL, 0) == -1 && errno == ECHILD, "SIG_IGN: the child is reaped by itself");
	CHECK(reported_action(SIG_IGN), "sigaction() reports SIG_IGN");
	set_action(SIGCHLD, SIG_DFL, 0);
	counted(kq);
	run_children(2);
	count = counted(kq);
	CHECK(count == 2, "the default action again: 2 children, %ld counted", count);

	change_filter(kq, SIGCHLD, EV_DELETE);
	CHECK(kernel_catches_sigchld() != 1 && reported_action(SIG_DFL), "the default action once the filter is gone");

	printf(failures ? "%d checks FAILED\n" : "all checks passed\n", failures);
	return failures != 0;
}
