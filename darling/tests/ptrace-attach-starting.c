// Copyright (C) 2026 Lubos Dolezel
// Guest test: PT_ATTACHEXC on a process that was started a moment ago stops it with SIGSTOP, however far it has come,
// and does not end it. Each round starts a child, waits a little longer than the round before, and attaches.
//   clang ptrace-attach-starting.c -o ptrace-attach-starting && ./ptrace-attach-starting [rounds [step in microseconds]]
// Needs root on macOS. Prints PASS and exits 0.
#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

int main(int argc, char **argv)
{
	if (argc > 1 && strcmp(argv[1], "child") == 0) {
		alarm(60);
		for (;;)
			usleep(1000);
	}

	int rounds = argc > 1 ? atoi(argv[1]) : 40, step = argc > 2 ? atoi(argv[2]) : 500, failures = 0;
	alarm(120);
	for (int i = 0; i < rounds; i++) {
		char *args[] = { argv[0], "child", NULL };
		pid_t pid;
		int status = 0, again = 0, end = 0, error = posix_spawn(&pid, argv[0], NULL, NULL, args, environ);
		if (error != 0) {
			printf("FAIL posix_spawn: %s\n", strerror(error));
			return 1;
		}
		usleep(i * step);
		int attached = ptrace(PT_ATTACHEXC, pid, 0, 0);
		error = errno;
		pid_t got = waitpid(pid, &status, WUNTRACED);
		if (attached != 0 || got != pid || !WIFSTOPPED(status) || WSTOPSIG(status) != SIGSTOP) {
			printf("FAIL after %d us: attach %d (%s), waitpid %d status %#x, want a stop with SIGSTOP\n", i * step, attached,
				attached ? strerror(error) : "ok", (int) got, status);
			failures++;
		} else {
			// no other stop, and it still runs
			usleep(20000);
			got = waitpid(pid, &again, WUNTRACED | WNOHANG);
			if (got != 0) {
				printf("FAIL after %d us: a second status %#x\n", i * step, again);
				failures++;
			}
		}
		kill(pid, SIGKILL);
		while (waitpid(pid, &end, 0) == pid && !WIFEXITED(end) && !WIFSIGNALED(end))
			;
	}
	if (failures) {
		printf("FAIL: %d of %d rounds\n", failures, rounds);
		return 1;
	}
	printf("PASS: %d rounds\n", rounds);
	return 0;
}
