/**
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

// Guest test of the inline TSD base read of os/tsd.h on arm64 (see tsd-base-inline.md): it must give what
// sys_thread_get_tsd_base() gives, in every thread, in a signal handler and in a forked child. "--bench" prints the
// cost of each read instead.

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <os/tsd.h>

extern void* sys_thread_get_tsd_base(void);

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); __atomic_fetch_add(&failures, 1, __ATOMIC_RELAXED); } } while (0)

// The inline read, the call and what the base holds must all agree: slot 0 is the thread's pthread_t and the errno
// slot points at its errno
static void check_here(const char* what)
{
	void** inline_base = _os_tsd_get_base();
	void** called_base = (void**)sys_thread_get_tsd_base();
	CHECK(inline_base == called_base, "%s: inline %p, call %p", what, (void*)inline_base, (void*)called_base);
	CHECK(inline_base != NULL, "%s: no base", what);
	if (inline_base)
	{
		CHECK(inline_base[__TSD_THREAD_SELF] == (void*)pthread_self(), "%s: slot 0 is %p, pthread_self() %p",
		      what, inline_base[__TSD_THREAD_SELF], (void*)pthread_self());
		CHECK(inline_base[__TSD_ERRNO] == (void*)&errno, "%s: errno slot is %p, &errno %p", what,
		      inline_base[__TSD_ERRNO], (void*)&errno);
	}
}

#define THREADS 128
static void* bases[THREADS];
// Darwin has no pthread barriers: the threads count themselves in and wait until all of them have
static int arrived, expected;

static void wait_for_all(void)
{
	__atomic_add_fetch(&arrived, 1, __ATOMIC_SEQ_CST);
	while (__atomic_load_n(&arrived, __ATOMIC_SEQ_CST) < expected)
		usleep(100);
}

static void* thread_main(void* arg)
{
	long n = (long)arg;
	check_here("thread");
	bases[n] = _os_tsd_get_base();
	wait_for_all();
	for (int i = 0; i < 20000; i++)
	{
		if (_os_tsd_get_base() != bases[n] || (void*)sys_thread_get_tsd_base() != bases[n])
		{
			CHECK(0, "thread %ld: base changed", n);
			break;
		}
	}
	return NULL;
}

static void* in_handler_inline;
static void* in_handler_call;
static void on_signal(int sig)
{
	in_handler_inline = _os_tsd_get_base();
	in_handler_call = sys_thread_get_tsd_base();
}

static double ns_per_call(void* (*get)(void), long n)
{
	struct timespec t0, t1;
	void* sink = NULL;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (long i = 0; i < n; i++)
		sink = get();
	clock_gettime(CLOCK_MONOTONIC, &t1);
	return ((t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec)) / n + (sink == NULL);
}

static void* call_get(void) { return sys_thread_get_tsd_base(); }
static void* inline_get(void) { return _os_tsd_get_base(); }

int main(int argc, char** argv)
{
	if (argc > 1 && strcmp(argv[1], "--bench") == 0)
	{
		for (int round = 0; round < 3; round++)
		{
			// both are called through a function pointer, so the loop costs the same for both
			void* (*volatile call)(void) = call_get;
			void* (*volatile inl)(void) = inline_get;
			printf("sys_thread_get_tsd_base(): %.2f ns, _os_tsd_get_base(): %.2f ns, slot offset %lu\n",
			       ns_per_call(call, 100000000), ns_per_call(inl, 100000000), __darling_tsd_slot_offset);
		}
		return 0;
	}

	check_here("main thread");
	printf("slot offset %lu\n", __darling_tsd_slot_offset);

	pthread_t th[THREADS];
	expected = THREADS;
	for (long i = 0; i < THREADS; i++)
	{
		if (pthread_create(&th[i], NULL, thread_main, (void*)i) != 0)
		{
			printf("FAIL line %d: pthread_create %ld failed\n", __LINE__, i);
			return 1;
		}
	}
	for (int i = 0; i < THREADS; i++)
		pthread_join(th[i], NULL);
	for (int i = 0; i < THREADS; i++)
	{
		for (int j = i + 1; j < THREADS; j++)
			CHECK(bases[i] != bases[j], "threads %d and %d share the base %p", i, j, bases[i]);
	}

	signal(SIGUSR1, on_signal);
	raise(SIGUSR1);
	CHECK(in_handler_inline == (void*)_os_tsd_get_base(), "inline in a handler: %p", in_handler_inline);
	CHECK(in_handler_call == in_handler_inline, "call in a handler: %p, inline %p", in_handler_call, in_handler_inline);

	// a forked child, and a thread of the child
	fflush(stdout);
	pid_t pid = fork();
	if (pid == 0)
	{
		int before = __atomic_load_n(&failures, __ATOMIC_RELAXED);
		check_here("forked child");
		pthread_t t;
		arrived = 0;
		expected = 1;
		if (pthread_create(&t, NULL, thread_main, (void*)0) != 0)
		{
			printf("FAIL line %d: child pthread_create failed\n", __LINE__);
			fflush(stdout);
			_exit(1);
		}
		pthread_join(t, NULL);
		fflush(stdout);
		_exit(__atomic_load_n(&failures, __ATOMIC_RELAXED) != before);
	}
	CHECK(pid > 0, "fork failed");
	if (pid > 0)
	{
		int status = 0;
		CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
		      "forked child failed (%d)", status);
	}

	if (__atomic_load_n(&failures, __ATOMIC_RELAXED))
		return 1;
	printf("PASS tsd base inline\n");
	return 0;
}
