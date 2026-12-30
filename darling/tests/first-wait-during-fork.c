// Two threads that wait for the first time while a third is in fork() each get their own wakeup.
//
// Build it for Darling (or a Mac) and run it there: cc -O1 -o first-wait-during-fork first-wait-during-fork.c && ./first-wait-during-fork 1000
// It is a race, and rare: run several copies at once on a machine with few CPUs.
//
// The pthread synchronizer inside Darling's libsystem_kernel is set up by a process's first contended call. A fork
// takes its locks, and did so only when it was set up already; the parent's side of the fork then released them if it
// was set up by then. Set up in between, by another thread, they were released without having been taken: two threads
// making their first calls got one waiter record between them, one wakeup was lost, and that thread slept for
// good on a condition already signalled.
// Each run is a new process (the setup happens once in a process's life): one thread forks while others make their first
// wait, all within a few microseconds of a moment near the fork's end (how long one takes is measured first), and are
// signalled. A run that isn't over after 5 seconds hung.
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char** environ;

struct waiter
{
	pthread_mutex_t mutex;
	pthread_cond_t condition;
	int signalled;
	uint64_t delay; // ns after the fork begins
};

#define WAITERS 12
static struct waiter waiters[WAITERS];

static _Atomic uint64_t go; // when the fork begins

static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

static void* forks(void* unused)
{
	atomic_store(&go, now());
	pid_t child = fork();
	if (child == 0)
		_exit(0);
	if (child > 0)
		waitpid(child, NULL, 0);
	return unused;
}

static void* waits(void* argument)
{
	struct waiter* w = argument;
	uint64_t start;
	while ((start = atomic_load(&go)) == 0)
		;
	while (now() < start + w->delay)
		;
	pthread_mutex_lock(&w->mutex);
	while (!w->signalled)
		pthread_cond_wait(&w->condition, &w->mutex);
	pthread_mutex_unlock(&w->mutex);
	return NULL;
}

static int one_run(unsigned seed)
{
	pthread_t forker, threads[WAITERS];
	uint64_t length = 0;

	alarm(5); // SIGALRM ends a run that hangs
	for (int i = 0; i < 3; i++)
	{
		uint64_t start = now();
		pid_t child = fork();
		if (child == 0)
			_exit(0);
		length = now() - start;
		waitpid(child, NULL, 0);
	}
	uint64_t moment = length / 2 + rand_r(&seed) % (length + 1);
	for (int i = 0; i < WAITERS; i++)
	{
		pthread_mutex_init(&waiters[i].mutex, NULL);
		pthread_cond_init(&waiters[i].condition, NULL);
		waiters[i].delay = moment + rand_r(&seed) % 10000;
		pthread_create(&threads[i], NULL, waits, &waiters[i]);
	}
	usleep(2000);
	pthread_create(&forker, NULL, forks, NULL);
	usleep(20000);
	for (int i = 0; i < WAITERS; i++)
	{
		pthread_mutex_lock(&waiters[i].mutex);
		waiters[i].signalled = 1;
		pthread_cond_signal(&waiters[i].condition);
		pthread_mutex_unlock(&waiters[i].mutex);
	}
	for (int i = 0; i < WAITERS; i++)
		pthread_join(threads[i], NULL);
	pthread_join(forker, NULL);
	return 0;
}

int main(int argc, char** argv)
{
	if (argc == 3 && strcmp(argv[1], "one") == 0)
		return one_run((unsigned) atoi(argv[2]));

	setvbuf(stdout, NULL, _IOLBF, 0);
	int runs = argc > 1 ? atoi(argv[1]) : 400, hung = 0, failed = 0, at_once = 2;
	for (int i = 0; i < runs; i += at_once)
	{
		pid_t children[2];
		for (int k = 0; k < at_once; k++)
		{
			char seed[16];
			snprintf(seed, sizeof(seed), "%d", i + k + 1);
			char* arguments[] = { argv[0], "one", seed, NULL };
			if (posix_spawn(&children[k], argv[0], NULL, NULL, arguments, environ) != 0)
				children[k] = -1;
		}
		for (int k = 0; k < at_once; k++)
		{
			int status = 0;
			if (children[k] < 0 || waitpid(children[k], &status, 0) != children[k])
				failed++;
			else if (WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM)
				hung++;
			else if (status != 0)
			{
				printf("first-wait-during-fork: run %d ended with %s %d\n", i + k + 1, WIFSIGNALED(status) ? "signal" : "exit code",
					WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
				failed++;
			}
		}
		if (hung >= 5)
		{
			runs = i + at_once;
			break;
		}
	}
	printf("first-wait-during-fork: %d runs, %d hung, %d failed: %s\n", runs, hung, failed, hung || failed ? "WRONG" : "right");
	return hung || failed;
}
