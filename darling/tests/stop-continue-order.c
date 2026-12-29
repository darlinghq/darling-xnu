// SIGSTOP and SIGCONT take effect in the order in which they are sent, however close together:
// - SIGSTOP, then SIGCONT: the process goes on, also if it was stopped already,
// - SIGCONT, then SIGSTOP: the process is stopped.
// Also: SIGSTOP stops a process that blocks every signal, a process group, and a process that has just been started.
//
// Build: clang -o stop-continue-order stop-continue-order.c
// Run without arguments (about 10 seconds). Exits with 0 if every check passed.

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define ROUNDS 50

extern char** environ;
static volatile long* beats; // the child counts here while it runs
static int failures;

static void* wait_forever(void* arg)
{
	for (;;)
		pause();
}

static pid_t start(int threads, int block)
{
	*beats = 0;
	pid_t pid = fork();
	if (pid == 0)
	{
		pthread_t thread;
		sigset_t all;
		setpgid(0, 0);
		sigfillset(&all);
		if (block)
			sigprocmask(SIG_SETMASK, &all, NULL);
		for (int i = 1; i < threads; i++)
			pthread_create(&thread, NULL, wait_forever, NULL);
		for (;;)
		{
			++*beats;
			usleep(100);
		}
	}
	while (*beats < 20)
		usleep(1000);
	return pid;
}

static int runs(int ms)
{
	long before = *beats;
	for (int i = 0; i < ms; i++)
	{
		if (*beats > before + 1)
			return 1;
		usleep(1000);
	}
	return 0;
}

static void end(pid_t pid)
{
	int status;
	kill(pid, SIGKILL);
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
}

static void report(int wrong, const char* what)
{
	printf("%s: %s: wrong %d of %d\n", wrong == 0 ? "ok" : "FAIL", what, wrong, ROUNDS);
	failures += wrong != 0;
}

static void check_order(int threads, int group)
{
	int stopped = 0, stopped_again = 0, running = 0;
	pid_t pid = start(threads, 0), target = group ? -pid : pid;

	for (int i = 0; i < ROUNDS; i++)
	{
		kill(target, SIGSTOP);
		kill(target, SIGCONT);
		if (!runs(100))
		{
			stopped++;
			kill(target, SIGCONT);
			runs(1000);
		}
		kill(target, SIGCONT);
		kill(target, SIGSTOP);
		usleep(3000);
		running += runs(20);
		kill(target, SIGSTOP);
		kill(target, SIGCONT);
		if (!runs(100))
		{
			stopped_again++;
			kill(target, SIGCONT);
			runs(1000);
		}
	}
	end(pid);
	printf("%s, %d thread(s)\n", group ? "a process group" : "a process", threads);
	report(stopped, "SIGSTOP, SIGCONT: goes on");
	report(running, "SIGCONT, SIGSTOP: is stopped");
	report(stopped_again, "stopped already, SIGSTOP, SIGCONT: goes on");
}

static int stops(pid_t pid)
{
	int status;
	for (int i = 0; i < 500; i++)
	{
		if (waitpid(pid, &status, WUNTRACED | WNOHANG) == pid)
			return WIFSTOPPED(status) && WSTOPSIG(status) == SIGSTOP;
		usleep(1000);
	}
	return 0;
}

int main(int argc, char** argv)
{
	int wrong = 0;

	if (argc > 1)
		wait_forever(NULL);
	beats = mmap(NULL, sizeof(*beats), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);

	check_order(1, 0);
	check_order(4, 0);
	check_order(1, 1);

	pid_t pid = start(1, 1);
	for (int i = 0; i < ROUNDS; i++)
	{
		kill(pid, SIGSTOP);
		usleep(3000);
		wrong += runs(20);
		kill(pid, SIGCONT);
		wrong += !runs(1000);
	}
	end(pid);
	report(wrong, "a process that blocks every signal is stopped");

	wrong = 0;
	for (int i = 0; i < ROUNDS; i++)
	{
		char* arguments[] = { argv[0], "wait", NULL };
		posix_spawn(&pid, argv[0], NULL, NULL, arguments, environ);
		usleep(i * 50);
		kill(pid, SIGSTOP);
		wrong += !stops(pid);
		end(pid);
	}
	report(wrong, "a process just started is stopped");

	printf(failures ? "%d checks FAILED\n" : "all checks passed\n", failures);
	return failures != 0;
}
