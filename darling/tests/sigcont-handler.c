// A handler for SIGCONT runs, whether the process was stopped or not, and SIGCONT behaves like other signals: it can be
// blocked, a handler without SA_RESTART ends a read() with EINTR, and one with it does not. The PT_CONTINUE of a
// debugger resumes the process without a signal, so it runs no handler.
//
// Build: clang -o sigcont-handler sigcont-handler.c
// Run without arguments. Exits with 0 if every check passed.

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile struct { int ready, handled, sender, returned, error; } *shared;
static int failures, fds[2];

static void on_sigcont(int sig, siginfo_t* info, void* context)
{
	shared->sender = info->si_pid;
	shared->handled++;
}

static void check(int ok, const char* what)
{
	printf("%s: %s\n", ok ? "ok" : "FAIL", what);
	failures += !ok;
}

enum { READ_RESTART, READ_EINTR, BLOCKED, TRACED };

static pid_t start(int kind)
{
	memset((void*) shared, 0, sizeof(*shared));
	pid_t pid = fork();
	if (pid != 0)
	{
		while (!shared->ready)
			usleep(1000);
		usleep(50 * 1000);
		return pid;
	}

	struct sigaction action = { .sa_sigaction = on_sigcont, .sa_flags = SA_SIGINFO | (kind == READ_EINTR ? 0 : SA_RESTART) };
	sigaction(SIGCONT, &action, NULL);
	if (kind == BLOCKED)
	{
		sigset_t set;
		sigemptyset(&set);
		sigaddset(&set, SIGCONT);
		sigprocmask(SIG_BLOCK, &set, NULL);
	}
	shared->ready = 1;
	if (kind == TRACED)
	{
		ptrace(PT_TRACE_ME, 0, 0, 0);
		raise(SIGSTOP);
	}
	char byte;
	ssize_t result = read(fds[0], &byte, 1);
	shared->error = errno;
	shared->returned = result == 1 ? 1 : -1;
	for (;;)
		pause();
}

static int stopped(pid_t pid)
{
	int status;
	return waitpid(pid, &status, WUNTRACED) == pid && WIFSTOPPED(status);
}

static void end(pid_t pid)
{
	int status;
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);
}

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	shared = mmap(NULL, sizeof(*shared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
	pipe(fds);

	pid_t pid = start(READ_RESTART);
	kill(pid, SIGCONT);
	usleep(100 * 1000);
	check(shared->handled == 1 && shared->sender == getpid(), "the handler runs in a process that was not stopped");
	check(shared->returned == 0, "with SA_RESTART read() goes on");
	kill(pid, SIGSTOP);
	check(stopped(pid), "the process stops");
	check(shared->handled == 1, "no handler runs while it is stopped");
	kill(pid, SIGCONT);
	usleep(100 * 1000);
	check(shared->handled == 2 && shared->returned == 0, "the handler runs when it goes on, and read() goes on");
	end(pid);

	pid = start(READ_EINTR);
	kill(pid, SIGCONT);
	usleep(100 * 1000);
	check(shared->handled == 1 && shared->returned == -1 && shared->error == EINTR, "without SA_RESTART read() returns EINTR");
	end(pid);

	pid = start(BLOCKED);
	kill(pid, SIGSTOP);
	stopped(pid);
	kill(pid, SIGCONT);
	usleep(100 * 1000);
	write(fds[1], "x", 1);
	usleep(100 * 1000);
	check(shared->handled == 0 && shared->returned == 1, "a blocked SIGCONT ends the stop, but runs no handler");
	end(pid);

	pid = start(TRACED);
	check(stopped(pid), "a traced process stops");
	ptrace(PT_CONTINUE, pid, (caddr_t) 1, 0);
	usleep(100 * 1000);
	write(fds[1], "x", 1);
	usleep(100 * 1000);
	check(shared->returned == 1 && shared->handled == 0, "PT_CONTINUE runs no handler");
	end(pid);

	printf(failures ? "%d checks FAILED\n" : "all checks passed\n", failures);
	return failures != 0;
}
