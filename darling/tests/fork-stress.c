// Copyright (C) 2026 Lubos Dolezel
//
// Guest stress test of fork(), vfork() and posix_spawn() from several threads.
//   clang -arch x86_64|i386|ppc fork-stress.c -o fork-stress && ./fork-stress [forks per thread]
// Checks: nothing hangs (watchdog), every child is reaped with its own status, no descriptor is left
// behind in the parent or a child, also with the standard input closed and with the descriptor table
// full. (EVFILT_PROC right after fork() is checked strictly by fork-checkin-evfilt-proc.c.)
// Darling's ppc slice has no kqueue, so the ppc build skips the EVFILT_PROC registration.
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/event.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

#define WORKERS 6
#define SCAN 4096

static int iterations = 100;
static int mixed;
static int baseline_high;
static volatile int failures;

static void fail(const char* what, int a, int b)
{
	fprintf(stderr, "FAIL: %s (%d, %d, errno=%d)\n", what, a, b, errno);
	__sync_fetch_and_add(&failures, 1);
}

// pipes above the numbers that open() hands out to this program
static int high_pipes(void)
{
	int n = 0;
	struct stat st;
	for (int fd = 256; fd < SCAN; fd++)
		if (fstat(fd, &st) == 0 && S_ISFIFO(st.st_mode))
			n++;
	return n;
}

static int low_descriptors(void)
{
	int n = 0;
	for (int fd = 0; fd < 256; fd++)
		if (fcntl(fd, F_GETFD) >= 0)
			n++;
	return n;
}

static void reap(pid_t pid, int code)
{
	int status = 0;
	pid_t r;
	while ((r = waitpid(pid, &status, 0)) < 0 && errno == EINTR)
		;
	if (r != pid || !WIFEXITED(status) || WEXITSTATUS(status) != code)
		fail("waitpid", (int)pid, status);
}

static void* worker(void* arg)
{
	int id = (int)(long)arg;
#ifndef __ppc__
	int kq = kqueue();
#endif
	for (int i = 0; i < iterations; i++) {
		int kind = mixed ? (i + id) % 3 : 0;
		int code = (i + id) % 100;
		if (kind == 0) {
			pid_t pid = fork();
			if (pid == 0) {
				int extra = high_pipes() - baseline_high;
				_exit(extra > 0 ? 120 : code);
			}
			if (pid < 0) {
				fail("fork", i, id);
				continue;
			}
#ifndef __ppc__
			struct kevent chg;
			EV_SET(&chg, pid, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, NULL);
			// ESRCH is legitimate only for a child which has already exited
			if (kevent(kq, &chg, 1, NULL, 0, NULL) != 0 && errno != ESRCH)
				fail("EVFILT_PROC", (int)pid, i);
#endif
			reap(pid, code);
		} else if (kind == 1) {
			pid_t pid = vfork();
			if (pid == 0)
				_exit(code);
			if (pid < 0) {
				fail("vfork", i, id);
				continue;
			}
			reap(pid, code);
		} else {
			pid_t pid;
			char* argv[] = { "true", NULL };
			int err = posix_spawn(&pid, "/usr/bin/true", NULL, NULL, argv, environ);
			if (err != 0) {
				fail("posix_spawn", err, i);
				continue;
			}
			reap(pid, 0);
		}
	}
#ifndef __ppc__
	close(kq);
#endif
	return NULL;
}

static void run(const char* name, int mix)
{
	pthread_t th[WORKERS];
	mixed = mix;
	baseline_high = high_pipes();
	int before = low_descriptors();
	alarm(300);
	for (long i = 0; i < WORKERS; i++)
		if (pthread_create(&th[i], NULL, worker, (void*)i) != 0)
			fail("pthread_create", (int)i, 0);
	for (int i = 0; i < WORKERS; i++)
		pthread_join(th[i], NULL);
	alarm(0);
	if (low_descriptors() != before)
		fail("descriptor leak", before, low_descriptors());
	if (high_pipes() != baseline_high)
		fail("pipe leak", baseline_high, high_pipes());
	fprintf(stderr, "%s done, failures=%d\n", name, failures);
}

int main(int argc, char** argv)
{
	if (argc > 1)
		iterations = atoi(argv[1]);
	run("fork", 0);
	run("fork+vfork+posix_spawn", 1);

	int saved = dup(0);
	close(0);
	run("closed stdin", 0);
	if (saved >= 0) {
		dup2(saved, 0);
		close(saved);
	}

	// a fork needs no free descriptor of the program's
	struct rlimit lim, low;
	getrlimit(RLIMIT_NOFILE, &lim);
	low = lim;
	low.rlim_cur = 64;
	if (setrlimit(RLIMIT_NOFILE, &low) != 0)
		fail("setrlimit", 0, 0);
	int fds[64], n = 0;
	while (n < 64 && (fds[n] = open("/dev/null", O_RDONLY)) >= 0)
		n++;
	alarm(60);
	for (int i = 0; i < 20; i++) {
		pid_t pid = fork();
		if (pid == 0)
			_exit(7);
		if (pid < 0)
			fail("fork with a full descriptor table", i, 0);
		else
			reap(pid, 7);
	}
	alarm(0);
	while (n > 0)
		close(fds[--n]);
	setrlimit(RLIMIT_NOFILE, &lim);

	printf("%s (failures=%d)\n", failures ? "FAIL" : "PASS", failures);
	return failures != 0;
}
