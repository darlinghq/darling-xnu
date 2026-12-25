// Concurrent fork() followed immediately by EVFILT_PROC registration in the parent.
// If fork() returns before the child finishes checking in with darlingserver, kevent()
// fails with ESRCH and NOTE_EXIT is never registered (the race that deadlocks launchd).
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/event.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define WORKERS 4
#define ITERS 30

static void* worker(void* arg)
{
	(void)arg;
	int kq = kqueue();
	if (kq < 0) {
		perror("kqueue");
		return (void*)1;
	}
	int errors = 0;
	for (int i = 0; i < ITERS; i++) {
		int go_pipe[2];
		if (pipe(go_pipe) != 0) {
			perror("pipe");
			errors++;
			break;
		}
		pid_t pid = fork();
		if (pid < 0) {
			perror("fork");
			close(go_pipe[0]);
			close(go_pipe[1]);
			errors++;
			break;
		}
		if (pid == 0) {
			char c;
			close(go_pipe[1]);
			while (read(go_pipe[0], &c, 1) < 0 && errno == EINTR)
				;
			close(go_pipe[0]);
			_exit(0);
		}
		close(go_pipe[0]);

		struct kevent chg, ev = { 0 };
		struct timespec ts = { 5, 0 };
		EV_SET(&chg, pid, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, NULL);
		int registered = kevent(kq, &chg, 1, NULL, 0, NULL) == 0;
		if (!registered) {
			fprintf(stderr, "kevent EVFILT_PROC pid=%d failed: errno=%d\n", pid, errno);
			errors++;
		}
		char go = 1;
		while (write(go_pipe[1], &go, 1) < 0 && errno == EINTR)
			;
		close(go_pipe[1]);
		if (registered) {
			int n = kevent(kq, NULL, 0, &ev, 1, &ts);
			if (n != 1 || ev.ident != (uintptr_t)pid || !(ev.fflags & NOTE_EXIT)) {
				fprintf(stderr, "kevent NOTE_EXIT pid=%d n=%d fflags=0x%x\n", pid, n, n == 1 ? ev.fflags : 0);
				errors++;
			}
		}
		int status = 0;
		while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
			;
	}
	close(kq);
	return (void*)(long)errors;
}

int main(void)
{
	pthread_t th[WORKERS];
	long errors = 0;
	for (int i = 0; i < WORKERS; i++) {
		if (pthread_create(&th[i], NULL, worker, NULL) != 0) {
			perror("pthread_create");
			return 2;
		}
	}
	for (int i = 0; i < WORKERS; i++) {
		void* r = NULL;
		pthread_join(th[i], &r);
		errors += (long)r;
	}
	printf("%s (errors=%ld, forks=%d)\n", errors ? "FAIL" : "PASS", errors, WORKERS * ITERS);
	return errors != 0;
}
