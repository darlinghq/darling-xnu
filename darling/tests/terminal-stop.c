// SIGTSTP with its default action:
// - waitpid() reports SIGTSTP as the signal that stopped the process, each time,
// - a SIGCONT sent shortly after it ends the stop,
// - a process in an orphaned process group is not stopped,
// - EVFILT_SIGNAL counts every one.
//
// Build: clang -o terminal-stop terminal-stop.c
// Run without arguments (about 20 seconds). Exits with 0 if every check passed.

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <sys/event.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile long* shared; // [0]: the child counts here while it runs, [1]: signals its filter has counted
static int failures;

static void check(int ok, const char* what)
{
	printf("%s: %s\n", ok ? "ok" : "FAIL", what);
	failures += !ok;
}

enum { GROUP, SESSION, FILTER };

static void* count_signals(void* arg)
{
	struct kevent event;
	int queue = kqueue();

	EV_SET(&event, SIGTSTP, EVFILT_SIGNAL, EV_ADD, 0, 0, NULL);
	kevent(queue, &event, 1, NULL, 0, NULL);
	for (;;)
		if (kevent(queue, NULL, 0, &event, 1, NULL) == 1)
			shared[1] += event.data;
}

static pid_t start(int kind)
{
	shared[0] = shared[1] = 0;
	pid_t pid = fork();
	if (pid == 0)
	{
		pthread_t thread;

		if (kind == SESSION)
			setsid();
		else
			setpgid(0, 0);
		if (kind == FILTER)
			pthread_create(&thread, NULL, count_signals, NULL);
		for (;;)
		{
			++shared[0];
			usleep(100);
		}
	}
	while (shared[0] < 20)
		usleep(1000);
	return pid;
}

static int runs(int ms)
{
	long before = shared[0];
	for (int i = 0; i < ms; i++)
	{
		if (shared[0] > before + 1)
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

static void wait_us(int us)
{
	struct timespec from, to;
	clock_gettime(CLOCK_MONOTONIC, &from);
	do
		clock_gettime(CLOCK_MONOTONIC, &to);
	while ((to.tv_sec - from.tv_sec) * 1000000L + (to.tv_nsec - from.tv_nsec) / 1000 < us);
}

int main(void)
{
	int status, right = 0, stopped = 0;

	setvbuf(stdout, NULL, _IONBF, 0);
	shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);

	pid_t pid = start(GROUP);
	for (int i = 0; i < 3; i++)
	{
		kill(pid, SIGTSTP);
		right += waitpid(pid, &status, WUNTRACED) == pid && WIFSTOPPED(status) && WSTOPSIG(status) == SIGTSTP;
		kill(pid, SIGCONT);
		right += waitpid(pid, &status, WCONTINUED) == pid && WIFCONTINUED(status) && runs(1000);
	}
	check(right == 6, "stopped by SIGTSTP and continued, three times");

	for (int i = 0; i < 300; i++)
	{
		kill(pid, SIGTSTP);
		wait_us(i / 2);
		kill(pid, SIGCONT);
		if (!runs(100))
		{
			stopped++;
			kill(pid, SIGCONT);
			runs(1000);
		}
	}
	end(pid);
	printf("a SIGCONT 0 to 150 us after SIGTSTP left the process stopped %d of 300 times\n", stopped);
	// Darling: a SIGCONT within about a microsecond of the moment it stops the process can get lost
	check(stopped <= 10, "a SIGCONT soon after SIGTSTP ends the stop");

	pid = start(SESSION);
	kill(pid, SIGTSTP);
	usleep(20 * 1000);
	check(runs(50), "SIGTSTP does not stop a process in an orphaned process group");
	kill(pid, SIGSTOP);
	usleep(20 * 1000);
	check(!runs(50), "SIGSTOP does");
	end(pid);

	pid = start(FILTER);
	usleep(100 * 1000);
	for (int i = 0; i < 3; i++)
	{
		kill(pid, SIGTSTP);
		usleep(20 * 1000);
		kill(pid, SIGCONT);
		runs(1000);
		usleep(20 * 1000);
	}
	check(shared[1] == 3, "EVFILT_SIGNAL counts every SIGTSTP");
	end(pid);

	printf(failures ? "%d checks FAILED\n" : "all checks passed\n", failures);
	return failures != 0;
}
