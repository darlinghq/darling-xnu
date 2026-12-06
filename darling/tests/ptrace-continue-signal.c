// ptrace(PT_CONTINUE, pid, (caddr_t)1, signal): the stopped tracee resumes and a non-zero signal is delivered to it
// (BSD signal numbers): a handler of the tracee runs, and SIGKILL kills it; 0 delivers nothing. Errors are BSD errnos:
// EPERM for pid < 2 and for a process that this one does not trace, ESRCH for a process that does not exist (also an
// exited child that has not been reaped), EBUSY for a tracee that is not stopped, ENOTSUP for a resume address other
// than 1, EINVAL for a signal outside 1..NSIG-1 and for an unknown request. A failed PT_CONTINUE leaves the tracee
// stopped.
// Observed on macOS 26.7.3 and 10.14.4 (x86_64); see ptrace-continue-signal.md for what Darling does differently.
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;

#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } } while (0)

#define HANDLER_RAN 42
#define HANDLER_DID_NOT_RUN 1

static volatile sig_atomic_t usr1_seen;
static void on_usr1(int sig) { (void)sig; usr1_seen = 1; }

// A child that declares itself traced, stops itself, and after it is resumed reports whether SIGUSR1 reached it.
static pid_t spawn_stopped_tracee(void)
{
	pid_t pid = fork();
	if (pid == 0) {
		setpgid(0, 0); // a process group of its own is never orphaned, so SIGTSTP below really stops it
		signal(SIGUSR1, on_usr1);
		if (ptrace(PT_TRACE_ME, 0, 0, 0) != 0)
			_exit(100);
		raise(SIGSTOP);
		for (int i = 0; i < 50 && !usr1_seen; i++)
			usleep(10000);
		_exit(usr1_seen ? HANDLER_RAN : HANDLER_DID_NOT_RUN);
	}
	int st = 0;
	pid_t r = waitpid(pid, &st, WUNTRACED);
	if (r != pid || !WIFSTOPPED(st)) {
		printf("FAIL: the tracee did not stop\n");
		failures++;
	}
	return pid;
}

static int ptrace_errno(int req, pid_t pid, caddr_t addr, int data)
{
	errno = 0;
	if (ptrace(req, pid, addr, data) == 0)
		return 0;
	return errno ? errno : -1;
}

static int finish(pid_t pid, int *status)
{
	return waitpid(pid, status, 0) == pid;
}

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	int st;

	// signal delivered
	pid_t t = spawn_stopped_tracee();
	CHECK(ptrace_errno(PT_CONTINUE, t, (caddr_t)1, SIGUSR1) == 0, "PT_CONTINUE with SIGUSR1 succeeds");
	CHECK(finish(t, &st) && WIFEXITED(st) && WEXITSTATUS(st) == HANDLER_RAN, "SIGUSR1 passed to PT_CONTINUE reaches the tracee's handler");

	// no signal
	t = spawn_stopped_tracee();
	CHECK(ptrace_errno(PT_CONTINUE, t, (caddr_t)1, 0) == 0, "PT_CONTINUE with no signal succeeds");
	CHECK(finish(t, &st) && WIFEXITED(st) && WEXITSTATUS(st) == HANDLER_DID_NOT_RUN, "PT_CONTINUE with 0 delivers no signal");

	// a traced child that is not stopped
	t = fork();
	if (t == 0) {
		if (ptrace(PT_TRACE_ME, 0, 0, 0) != 0)
			_exit(100);
		for (int i = 0; i < 500; i++)
			usleep(10000);
		_exit(1);
	}
	usleep(100000);
	CHECK(ptrace_errno(PT_CONTINUE, t, (caddr_t)1, 0) == EBUSY, "a tracee that is not stopped is EBUSY");
	kill(t, SIGKILL);
	waitpid(t, &st, 0);

	// error paths, on one stopped tracee that must still be stopped at the end
	t = spawn_stopped_tracee();
	CHECK(ptrace_errno(PT_CONTINUE, 0, (caddr_t)1, 0) == EPERM, "pid 0 is EPERM");
	CHECK(ptrace_errno(PT_CONTINUE, 1, (caddr_t)1, 0) == EPERM, "pid 1 is EPERM");
	if (getppid() >= 2) // pid 1 would be answered by the pid check above
		CHECK(ptrace_errno(PT_CONTINUE, getppid(), (caddr_t)1, 0) == EPERM, "a process this one does not trace is EPERM");
	CHECK(ptrace_errno(PT_CONTINUE, t, (caddr_t)0x1000, 0) == ENOTSUP, "a resume address other than 1 is ENOTSUP");
	CHECK(ptrace_errno(PT_CONTINUE, t, (caddr_t)1, NSIG) == EINVAL, "signal NSIG is EINVAL");
	CHECK(ptrace_errno(PT_CONTINUE, t, (caddr_t)1, -1) == EINVAL, "signal -1 is EINVAL");
	CHECK(ptrace_errno(1234, t, (caddr_t)1, 0) == EINVAL, "an unknown request is EINVAL");
	CHECK(waitpid(t, &st, WNOHANG | WCONTINUED) == 0, "failed PT_CONTINUE calls leave the tracee stopped");
	if (ptrace_errno(PT_CONTINUE, t, (caddr_t)1, SIGKILL) != 0) {
		printf("FAIL: PT_CONTINUE with SIGKILL succeeds\n");
		failures++;
		kill(t, SIGKILL);
	}
	CHECK(finish(t, &st) && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL, "SIGKILL passed to PT_CONTINUE kills the tracee");

	// a process that is gone: an exited child, before and after it is reaped
	t = fork();
	if (t == 0)
		_exit(0);
	siginfo_t si;
	waitid(P_PID, t, &si, WEXITED | WNOWAIT);
	CHECK(ptrace_errno(PT_CONTINUE, t, (caddr_t)1, 0) == ESRCH, "an exited child that has not been reaped is ESRCH");
	waitpid(t, &st, 0);
	CHECK(ptrace_errno(PT_CONTINUE, t, (caddr_t)1, 0) == ESRCH, "a process that does not exist is ESRCH");

	if (failures == 0)
		printf("PASS: PT_CONTINUE signal delivery and errors\n");
	return failures != 0;
}
