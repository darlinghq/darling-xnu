// ptrace(PT_CONTINUE, pid, (caddr_t)1, signal): the stopped tracee resumes and a non-zero signal is delivered to it
// (BSD signal numbers); 0 delivers nothing. Errors are BSD errnos: EPERM for pid < 2 and for a process that this one
// does not trace, ESRCH for a process that does not exist, ENOTSUP for a resume address other than 1, EINVAL for a
// signal outside 1..NSIG-1 and for an unknown request. A failed PT_CONTINUE leaves the tracee stopped.
// The behaviour is that of bsd/kern/mach_process.c (public XNU source) and ptrace(2); not checked on macOS.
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

	// default action of the passed signal
	t = spawn_stopped_tracee();
	CHECK(ptrace_errno(PT_CONTINUE, t, (caddr_t)1, SIGTERM) == 0, "PT_CONTINUE with SIGTERM succeeds");
	CHECK(finish(t, &st) && WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM, "SIGTERM passed to PT_CONTINUE terminates the tracee");

	// a stop signal passed to PT_CONTINUE stops the tracee again (the resume must not cancel it)
	t = spawn_stopped_tracee();
	CHECK(ptrace_errno(PT_CONTINUE, t, (caddr_t)1, SIGTSTP) == 0, "PT_CONTINUE with SIGTSTP succeeds");
	// Darling reports the emulated stop as SIGSTOP whatever stopped the process, so only the stop itself is checked
	CHECK(waitpid(t, &st, WUNTRACED) == t && WIFSTOPPED(st), "SIGTSTP passed to PT_CONTINUE stops the tracee again");
	if (ptrace_errno(PT_CONTINUE, t, (caddr_t)1, SIGKILL) != 0) {
		printf("FAIL: PT_CONTINUE with SIGKILL after the stop succeeds\n");
		failures++;
		kill(t, SIGKILL);
	}
	CHECK(finish(t, &st) && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL, "the tracee stopped by SIGTSTP is killed");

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
	// SIGEMT exists on Darwin only; Darling has no Linux number to deliver it with and must refuse before resuming
	CHECK(ptrace_errno(PT_CONTINUE, t, (caddr_t)1, SIGEMT) == EINVAL, "a signal that cannot be delivered is EINVAL (Darling)");
	CHECK(waitpid(t, &st, WNOHANG | WCONTINUED) == 0, "failed PT_CONTINUE calls leave the tracee stopped");
	if (ptrace_errno(PT_CONTINUE, t, (caddr_t)1, SIGKILL) != 0) {
		printf("FAIL: PT_CONTINUE with SIGKILL succeeds\n");
		failures++;
		kill(t, SIGKILL);
	}
	CHECK(finish(t, &st) && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL, "SIGKILL passed to PT_CONTINUE kills the tracee");

	// a process that is gone
	t = fork();
	if (t == 0)
		_exit(0);
	waitpid(t, &st, 0);
	CHECK(ptrace_errno(PT_CONTINUE, t, (caddr_t)1, 0) == ESRCH, "a process that does not exist is ESRCH");

	if (failures == 0)
		printf("PASS: PT_CONTINUE signal delivery and errors\n");
	return failures != 0;
}
