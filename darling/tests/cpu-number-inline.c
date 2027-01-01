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

// Guest test of the inline rseq cpu_id offset read in os/tsd.h on arm64 (see cpu-number-inline.md).

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <os/tsd.h>

extern long sys_thread_get_rseq_cpu_id_offset(void);

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); __atomic_fetch_add(&failures, 1, __ATOMIC_RELAXED); } } while (0)

static unsigned int getcpu_syscall(void)
{
	unsigned int cpu = ~0u;
	int status = ((int (*)(int, long, long, long, long, long, long))__linux_syscall)(
		__NR_getcpu, (long)&cpu, 0, 0, 0, 0, 0);
	CHECK(status == 0, "getcpu syscall failed: %d", status);
	return cpu;
}

static void check_cpu_matches_getcpu(const char* what)
{
	long inline_off = __atomic_load_n(&__darling_rseq_cpu_id_offset, __ATOMIC_RELAXED);
	long called_off = sys_thread_get_rseq_cpu_id_offset();
	CHECK(inline_off == called_off, "%s: inline offset %ld != call offset %ld", what, inline_off, called_off);

	int matched = 0;
	unsigned int last_before = ~0u, last_got = ~0u, last_after = ~0u;
	for (int attempt = 0; attempt < 16; attempt++)
	{
		unsigned int before = getcpu_syscall();
		unsigned int got = _os_cpu_number();
		unsigned int after = getcpu_syscall();
		last_before = before;
		last_got = got;
		last_after = after;
		if (before == after)
		{
			matched = (got == before);
			break;
		}
	}
	CHECK(matched, "%s: _os_cpu_number()=%u disagreed with getcpu (%u..%u)", what, last_got, last_before, last_after);
}

#define THREADS 64
static int arrived, expected;

static void wait_for_all(void)
{
	__atomic_add_fetch(&arrived, 1, __ATOMIC_SEQ_CST);
	while (__atomic_load_n(&arrived, __ATOMIC_SEQ_CST) < expected)
		usleep(100);
}

static void* thread_main(void* arg)
{
	(void)arg;
	check_cpu_matches_getcpu("thread");
	wait_for_all();
	for (int i = 0; i < 20000; i++)
	{
		if ((i & 4095) == 0)
			check_cpu_matches_getcpu("thread-loop");
		else
			(void)_os_cpu_number();
	}
	check_cpu_matches_getcpu("thread-post");
	return NULL;
}

static volatile sig_atomic_t handler_ran;
static volatile sig_atomic_t handler_cpu;

static void on_signal(int sig)
{
	(void)sig;
	handler_cpu = (sig_atomic_t)_os_cpu_number();
	handler_ran = 1;
}

static unsigned int call_cpu(void)
{
	long rseq_offset = sys_thread_get_rseq_cpu_id_offset();
	if (__builtin_expect(rseq_offset != 0, 1))
	{
		int cpu = __atomic_load_n(
			(const int*)((const char*)__builtin_thread_pointer() + rseq_offset),
			__ATOMIC_RELAXED);
		if (__builtin_expect(cpu >= 0, 1))
			return (unsigned int)cpu;
	}
	return getcpu_syscall();
}

static unsigned int inline_cpu(void)
{
	return _os_cpu_number();
}

static double ns_per_call(unsigned int (*fn)(void), long n)
{
	struct timespec t0, t1;
	unsigned int sink = 0;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (long i = 0; i < n; i++)
		sink += fn();
	clock_gettime(CLOCK_MONOTONIC, &t1);
	return ((t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec)) / n + (sink == ~0u);
}

int main(int argc, char** argv)
{
	if (argc > 1 && strcmp(argv[1], "--bench") == 0)
	{
		for (int round = 0; round < 3; round++)
		{
			unsigned int (*volatile call)(void) = call_cpu;
			unsigned int (*volatile inl)(void) = inline_cpu;
			printf("call_cpu(): %.2f ns, _os_cpu_number(): %.2f ns, rseq offset %ld\n",
			       ns_per_call(call, 100000000), ns_per_call(inl, 100000000),
			       __atomic_load_n(&__darling_rseq_cpu_id_offset, __ATOMIC_RELAXED));
		}
		return 0;
	}

	long saved_offset = __atomic_load_n(&__darling_rseq_cpu_id_offset, __ATOMIC_RELAXED);
	printf("rseq offset %ld (%s)\n", saved_offset,
	       saved_offset != 0 ? "inline fast path active" : "rseq unavailable, getcpu fallback only");
	check_cpu_matches_getcpu("main thread");

	// Single-threaded fallback check: zero offset must fall back cleanly to __NR_getcpu.
	__atomic_store_n(&__darling_rseq_cpu_id_offset, 0, __ATOMIC_RELAXED);
	check_cpu_matches_getcpu("zero-offset fallback");
	__atomic_store_n(&__darling_rseq_cpu_id_offset, saved_offset, __ATOMIC_RELAXED);
	check_cpu_matches_getcpu("restored offset");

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

	signal(SIGUSR1, on_signal);
	int sig_matched = 0;
	unsigned int sig_before = ~0u, sig_after = ~0u;
	sig_atomic_t sig_got = -1;
	for (int attempt = 0; attempt < 16; attempt++)
	{
		handler_ran = 0;
		handler_cpu = -1;
		sig_before = getcpu_syscall();
		raise(SIGUSR1);
		sig_after = getcpu_syscall();
		sig_got = handler_cpu;
		if (handler_ran == 1 && sig_before == sig_after)
		{
			sig_matched = (sig_got == (sig_atomic_t)sig_before);
			break;
		}
	}
	CHECK(handler_ran == 1, "signal handler did not run");
	CHECK(sig_matched, "signal handler cpu %d disagreed with getcpu (%u..%u)", (int)sig_got, sig_before, sig_after);

	fflush(stdout);
	pid_t pid = fork();
	if (pid == 0)
	{
		int before = __atomic_load_n(&failures, __ATOMIC_RELAXED);
		check_cpu_matches_getcpu("forked child");
		pthread_t t;
		arrived = 0;
		expected = 1;
		if (pthread_create(&t, NULL, thread_main, NULL) != 0)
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
	printf("PASS cpu number inline\n");
	return 0;
}
