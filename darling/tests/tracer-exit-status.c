// The exit status that wait4() gives the tracer of a process, when the tracer is not its parent.
//
// On XNU the traced process becomes the tracer's child for the time (bsd/kern/mach_process.c, PT_ATTACH), so the tracer's
// wait4() reports how it ended, and the real parent's wait4() reports the same afterwards. A parent that waits at the same
// time, as an IDE or lldb does for the program it launched for debugserver, must not cost the tracer the status.
//
//   parent forks the target, which sleeps until it is told to go, and the tracer
//   tracer: ptrace(PT_ATTACH), waits for the stop, ptrace(PT_CONTINUE), tells the target to go, waits for its end
//   parent: is blocked in waitpid() for the target all the time (or in waitid())
// Each way to end runs ROUNDS times; the target exits with 0, 7 or 255, or is ended by SIGKILL or SIGTERM.
//
// macOS lets a program attach to a process only if that one is signed with com.apple.security.get-task-allow, as Xcode
// signs debug builds: there, sign this program ad hoc with that entitlement.
//
// Passes on macOS and in Darling. Prints one PASS or FAIL line for each way to end; exits 0 if all passed.
//
// Copyright (C) 2026 Lubos Dolezel
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/ptrace.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#define ROUNDS 20

static void die(const char *what)
{
	perror(what);
	exit(2);
}

// The target would wait for ever for a tracer that failed.
static void tracer_failed(pid_t pid, const char *what)
{
	perror(what);
	kill(pid, SIGKILL);
	exit(2);
}

static void target(int go, int code, int sig)
{
	char byte;
	while (read(go, &byte, 1) < 0 && errno == EINTR)
		;
	if (sig != 0) {
		kill(getpid(), sig);
		for (;;)
			pause();
	}
	_exit(code);
}

// Exits with 0 if the target's status was the expected one; reports it otherwise.
static void tracer(pid_t pid, int go, int expected)
{
	int status = 0;
	struct rusage usage, untouched;
	pid_t got;

	memset(&untouched, 0xff, sizeof(untouched));
	usage = untouched;
	if (ptrace(PT_ATTACH, pid, 0, 0) != 0)
		tracer_failed(pid, "PT_ATTACH");
	while ((got = waitpid(pid, &status, 0)) < 0 && errno == EINTR)
		;
	if (got != pid || !WIFSTOPPED(status)) {
		printf("tracer: no stop after the attach: %d, status %#x, %s\n", got, status, strerror(errno));
		kill(pid, SIGKILL);
		exit(1);
	}
	if (ptrace(PT_CONTINUE, pid, (caddr_t)1, 0) != 0)
		tracer_failed(pid, "PT_CONTINUE");
	if (write(go, "g", 1) != 1)
		tracer_failed(pid, "write");
	for (;;) {
		while ((got = wait4(pid, &status, 0, &usage)) < 0 && errno == EINTR)
			;
		if (got != pid || !WIFSTOPPED(status))
			break;
		// stopped by the signal that is to end it: deliver it
		if (ptrace(PT_CONTINUE, pid, (caddr_t)1, WSTOPSIG(status)) != 0)
			tracer_failed(pid, "PT_CONTINUE with a signal");
	}
	if (got != pid || status != expected) {
		printf("tracer: wait4 gave %d, status %#x instead of %#x\n", got, status, expected);
		exit(1);
	}
	if (memcmp(&usage, &untouched, sizeof(usage)) == 0) {
		printf("tracer: wait4 did not fill in the resource usage\n");
		exit(1);
	}
	exit(0);
}

static int one(int code, int sig, int use_waitid)
{
	int go[2], status = 0;
	const int expected = sig ? sig : code << 8;

	if (pipe(go) != 0)
		die("pipe");
	pid_t pid = fork();
	if (pid == 0)
		target(go[0], code, sig);
	pid_t debugger = fork();
	if (debugger == 0)
		tracer(pid, go[1], expected);
	if (pid < 0 || debugger < 0)
		die("fork");

	int ok = 1;
	if (use_waitid) {
		siginfo_t info;
		int r;
		memset(&info, 0, sizeof(info));
		while ((r = waitid(P_PID, pid, &info, WEXITED)) != 0 && errno == EINTR)
			;
		if (r != 0 || info.si_code != (sig ? CLD_KILLED : CLD_EXITED)) {
			printf("parent: waitid gave %d, code %d\n", r, info.si_code);
			ok = 0;
		}
	} else {
		pid_t got;
		// Linux and XNU differ in whether the parent of a process that another one traces sees its stops
		while (((got = waitpid(pid, &status, 0)) < 0 && errno == EINTR) || (got == pid && WIFSTOPPED(status)))
			;
		if (got != pid || status != expected) {
			printf("parent: waitpid gave %d, status %#x instead of %#x\n", got, status, expected);
			ok = 0;
		}
	}
	while (waitpid(debugger, &status, 0) < 0 && errno == EINTR)
		;
	close(go[0]);
	close(go[1]);
	return ok && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

int main(void)
{
	static const struct { const char *name; int code, sig, use_waitid; } ways[] = {
		{ "exit 0", 0, 0, 0 }, { "exit 7", 7, 0, 0 }, { "exit 255", 255, 0, 0 },
		{ "SIGKILL", 0, SIGKILL, 0 }, { "SIGTERM", 0, SIGTERM, 0 }, { "exit 7, parent in waitid", 7, 0, 1 },
	};
	int failed = 0;

	setvbuf(stdout, NULL, _IONBF, 0);
	alarm(120);
	for (unsigned w = 0; w < sizeof(ways) / sizeof(ways[0]); w++) {
		int good = 0;
		for (int i = 0; i < ROUNDS; i++)
			good += one(ways[w].code, ways[w].sig, ways[w].use_waitid);
		printf("%s %s: %d of %d\n", good == ROUNDS ? "PASS" : "FAIL", ways[w].name, good, ROUNDS);
		failed |= good != ROUNDS;
	}
	return failed;
}
