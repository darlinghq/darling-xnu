// Copyright (C) 2026 Lubos Dolezel
//
// __ulock_wait with ULF_NO_ERRNO returns, once the wait is over, the number of other threads that still wait
// on the address (open-source XNU bsd/sys/ulock.h and bsd/kern/sys_ulock.c; libpthread's
// pthread_dependency_wait_np relies on getting 0 when it was the only waiter and crashes the process on any
// other positive value). Operations on memory shared between processes count the waiters of all processes.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/wait.h>

#define UL_COMPARE_AND_WAIT        1
#define UL_COMPARE_AND_WAIT_SHARED 3
#define ULF_NO_ERRNO               0x01000000

extern int __ulock_wait(uint32_t operation, void *addr, uint64_t value, uint32_t timeout);
extern int __ulock_wake(uint32_t operation, void *addr, uint64_t wake_value);

// pthread/dependency_private.h
typedef struct pthread_dependency_s {
	uint32_t __pdep_owner;
	uint32_t __pdep_opaque1;
	uint64_t __pdep_opaque2;
} pthread_dependency_t;
extern void pthread_dependency_fulfill_np(pthread_dependency_t *dep, void *value);
extern void *pthread_dependency_wait_np(pthread_dependency_t *dep);

static int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %d: %s\n", __LINE__, #cond); g_failures++; } } while (0)

static volatile uint32_t g_word;
static volatile int g_ret[2];
static volatile int g_ready[2];

static void *waiter(void *arg)
{
	int index = (int)(intptr_t) arg;
	__atomic_store_n(&g_ready[index], 1, __ATOMIC_SEQ_CST);
	g_ret[index] = __ulock_wait(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, (void *) &g_word, 0, 0);
	__atomic_store_n(&g_ready[index], 2, __ATOMIC_SEQ_CST);
	return NULL;
}

static void wait_until(volatile int *flag, int value)
{
	for (int i = 0; i < 5000 && __atomic_load_n(flag, __ATOMIC_SEQ_CST) != value; ++i)
		usleep(1000);
}

static void *shared_waiter(void *arg)
{
	(void) arg;
	__atomic_store_n(&g_ready[0], 1, __ATOMIC_SEQ_CST);
	g_ret[0] = __ulock_wait(UL_COMPARE_AND_WAIT_SHARED | ULF_NO_ERRNO, (void *) &g_word, 0, 0);
	return NULL;
}

static pthread_dependency_t *g_dependency;

static void *fulfiller(void *arg)
{
	(void) arg;
	usleep(100 * 1000);
	pthread_dependency_fulfill_np(g_dependency, (void *) 0x1234);
	return NULL;
}

int main(void)
{
	pthread_t t[2];

	setvbuf(stdout, NULL, _IOLBF, 0);

	// one waiter that is woken is the only one: nobody else waits
	g_ret[0] = -999;
	g_ready[0] = 0;
	pthread_create(&t[0], NULL, waiter, (void *) 0);
	wait_until(&g_ready[0], 1);
	usleep(100 * 1000);
	CHECK(__ulock_wake(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, (void *) &g_word, 0) == 0);
	pthread_join(t[0], NULL);
	printf("single waiter returned %d\n", g_ret[0]);
	CHECK(g_ret[0] == 0);

	// two waiters, woken one at a time: the first sees the other still waiting, the second sees nobody
	g_ret[0] = g_ret[1] = -999;
	g_ready[0] = g_ready[1] = 0;
	pthread_create(&t[0], NULL, waiter, (void *) 0);
	pthread_create(&t[1], NULL, waiter, (void *) 1);
	wait_until(&g_ready[0], 1);
	wait_until(&g_ready[1], 1);
	usleep(200 * 1000);
	CHECK(__ulock_wake(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, (void *) &g_word, 0) == 0);
	for (int i = 0; i < 5000 && g_ready[0] != 2 && g_ready[1] != 2; ++i)
		usleep(1000);
	int first = g_ready[0] == 2 ? 0 : 1;
	CHECK(g_ready[first] == 2 && g_ready[1 - first] == 1);
	CHECK(g_ret[first] == 1);
	CHECK(__ulock_wake(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, (void *) &g_word, 0) == 0);
	pthread_join(t[0], NULL);
	pthread_join(t[1], NULL);
	printf("two waiters returned %d then %d\n", g_ret[first], g_ret[1 - first]);
	CHECK(g_ret[1 - first] == 0);

	// a wait that returns because the value differs sees no waiters either
	g_word = 1;
	CHECK(__ulock_wait(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, (void *) &g_word, 0, 0) == 0);
	g_word = 0;

	// a timed-out wait reports the timeout
	CHECK(__ulock_wait(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, (void *) &g_word, 0, 20 * 1000) == -ETIMEDOUT);

	// on shared memory too, a lone waiter and a wait whose value differs see nobody else
	g_ret[0] = -999;
	g_ready[0] = 0;
	pthread_create(&t[0], NULL, shared_waiter, NULL);
	wait_until(&g_ready[0], 1);
	usleep(100 * 1000);
	CHECK(__ulock_wake(UL_COMPARE_AND_WAIT_SHARED | ULF_NO_ERRNO, (void *) &g_word, 0) == 0);
	pthread_join(t[0], NULL);
	CHECK(g_ret[0] == 0);
	g_word = 1;
	CHECK(__ulock_wait(UL_COMPARE_AND_WAIT_SHARED | ULF_NO_ERRNO, (void *) &g_word, 0, 0) == 0);
	g_word = 0;

	// waiters in two other processes are counted: woken one by one, the first sees the other and the second nobody
	uint32_t *shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
	CHECK(shared != MAP_FAILED);
	pid_t children[2];
	for (int i = 0; i < 2; ++i) {
		children[i] = fork();
		if (children[i] == 0) {
			int ret = __ulock_wait(UL_COMPARE_AND_WAIT_SHARED | ULF_NO_ERRNO, shared, 0, 5 * 1000 * 1000);
			_exit(ret >= 0 && ret < 100 ? ret : 100);
		}
	}
	usleep(500 * 1000);
	CHECK(__ulock_wait(UL_COMPARE_AND_WAIT_SHARED | ULF_NO_ERRNO, shared, 1, 0) == 2);
	int status, counts[2] = { -1, -1 };
	for (int i = 0; i < 2; ++i) {
		CHECK(__ulock_wake(UL_COMPARE_AND_WAIT_SHARED | ULF_NO_ERRNO, shared, 0) == 0);
		if (wait(&status) > 0 && WIFEXITED(status))
			counts[i] = WEXITSTATUS(status);
	}
	printf("waiters in other processes: %d then %d\n", counts[0], counts[1]);
	CHECK(counts[0] == 1 && counts[1] == 0);

	// pthread_dependency_wait_np, which crashes the process when the wait reports other waiters
	// the owner of a dependency is the thread that fulfills it
	pthread_dependency_t dependency = { 0, 0, 0 };
	g_dependency = &dependency;
	pthread_create(&t[1], NULL, fulfiller, NULL);
	dependency.__pdep_owner = pthread_mach_thread_np(t[1]);
	void *value = pthread_dependency_wait_np(&dependency);
	pthread_join(t[1], NULL);
	CHECK(value == (void *) 0x1234);

	printf(g_failures ? "FAILED\n" : "ok\n");
	return g_failures != 0;
}
