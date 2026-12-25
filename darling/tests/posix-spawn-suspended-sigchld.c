/*
 * This file is part of Darling.
 *
 * Copyright (C) 2026 Lubos Dolezel
 *
 * Darling is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Darling is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Darling.  If not, see <http://www.gnu.org/licenses/>.
 */

// A child spawned with POSIX_SPAWN_START_SUSPENDED is stopped before it runs, without the parent being signalled:
// the parent gets no SIGCHLD for that stop, so a blocking call in the parent is not interrupted by it. The stop is
// still reported to waitid(WSTOPPED) and, once, to waitpid(WUNTRACED) without a signal; the resume by SIGCONT is
// reported to waitpid(WCONTINUED).

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

static volatile sig_atomic_t chld_count;
static volatile sig_atomic_t chld_codes[8];

static void on_chld(int sig, siginfo_t* info, void* ctx)
{
	(void)sig; (void)ctx;
	if (chld_count < 8)
		chld_codes[chld_count] = info->si_code;
	chld_count++;
}

static int pipe_fds[2];
static volatile int reader_result;
static volatile int reader_errno;

static void* reader(void* arg)
{
	(void)arg;
	char c;
	ssize_t n = read(pipe_fds[0], &c, 1);
	reader_errno = n < 0 ? errno : 0;
	reader_result = (int)n;
	return NULL;
}

static void pause_ms(int ms)
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
	while (nanosleep(&ts, &ts) < 0 && errno == EINTR)
		;
}

static const char* code_name(int code)
{
	switch (code) {
	case CLD_EXITED: return "CLD_EXITED";
	case CLD_KILLED: return "CLD_KILLED";
	case CLD_DUMPED: return "CLD_DUMPED";
	case CLD_STOPPED: return "CLD_STOPPED";
	case CLD_CONTINUED: return "CLD_CONTINUED";
	default: return "other";
	}
}

int main(void)
{
	int failures = 0;

	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = on_chld;
	sa.sa_flags = SA_SIGINFO; // no SA_RESTART: a SIGCHLD would interrupt the reader
	sigemptyset(&sa.sa_mask);
	sigaction(SIGCHLD, &sa, NULL);

	if (pipe(pipe_fds) != 0) {
		perror("pipe");
		return 1;
	}
	pthread_t thread;
	pthread_create(&thread, NULL, reader, NULL);
	pause_ms(100);

	posix_spawnattr_t attr;
	posix_spawnattr_init(&attr);
	posix_spawnattr_setflags(&attr, POSIX_SPAWN_START_SUSPENDED);

	pid_t pid = 0;
	char* argv[] = { "/usr/bin/true", NULL };
	int err = posix_spawn(&pid, "/usr/bin/true", NULL, &attr, argv, environ);
	posix_spawnattr_destroy(&attr);
	if (err != 0) {
		printf("FAIL: posix_spawn: %s\n", strerror(err));
		return 1;
	}

	pause_ms(500);

	int after_spawn = chld_count;
	printf("SIGCHLD after the suspended spawn: %d", after_spawn);
	for (int i = 0; i < after_spawn && i < 8; i++)
		printf(" %s", code_name(chld_codes[i]));
	printf("\n");
	if (after_spawn != 0) {
		printf("FAIL: the parent was signalled for the stop at start\n");
		failures++;
	}

	// the reader must still be blocked: nothing interrupted it
	if (reader_result != 0 || reader_errno != 0) {
		printf("FAIL: the blocked read returned %d (errno %d)\n", reader_result, reader_errno);
		failures++;
	}

	// the stop is visible to waitid(WSTOPPED) without being consumed by WNOWAIT, then to waitpid(WUNTRACED) once
	siginfo_t si;
	memset(&si, 0, sizeof(si));
	if (waitid(P_PID, pid, &si, WSTOPPED | WNOHANG | WNOWAIT) != 0 || si.si_pid != pid || si.si_code != CLD_STOPPED) {
		printf("FAIL: waitid(WSTOPPED|WNOWAIT): pid %d code %d status %d\n", (int)si.si_pid, si.si_code, si.si_status);
		failures++;
	} else {
		printf("waitid: CLD_STOPPED status %d\n", si.si_status);
		if (si.si_status != 0) {
			printf("FAIL: the suspended child was stopped by a signal (%d)\n", si.si_status);
			failures++;
		}
	}
	int st = 0;
	pid_t r = waitpid(pid, &st, WUNTRACED | WNOHANG);
	if (r != pid || !WIFSTOPPED(st) || WSTOPSIG(st) != 0) {
		printf("FAIL: waitpid(WUNTRACED): %d status 0x%x\n", (int)r, st);
		failures++;
	}
	r = waitpid(pid, &st, WUNTRACED | WNOHANG);
	if (r != 0) {
		printf("FAIL: the stop was reported twice: %d status 0x%x\n", (int)r, st);
		failures++;
	}

	if (kill(pid, SIGCONT) != 0) {
		printf("FAIL: kill(SIGCONT): %s\n", strerror(errno));
		failures++;
	}

	int status = 0;
	pid_t w;
	while ((w = waitpid(pid, &status, WCONTINUED)) < 0 && errno == EINTR)
		;
	if (w == pid && WIFCONTINUED(status)) {
		printf("waitpid(WCONTINUED): continued\n");
		while ((w = waitpid(pid, &status, 0)) < 0 && errno == EINTR)
			;
	} else {
		printf("FAIL: waitpid(WCONTINUED) reported %d status 0x%x, not the resume\n", (int)w, status);
		failures++;
	}
	if (w != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("FAIL: waitpid %d status 0x%x\n", (int)w, status);
		failures++;
	}

	// wake the reader and finish
	write(pipe_fds[1], "x", 1);
	pthread_join(thread, NULL);

	if (failures == 0)
		printf("PASS\n");
	return failures != 0;
}
