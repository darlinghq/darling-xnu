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

// Host test of sys_thread_get_tsd_base() on arm64 (see tsd-base-slot.md). It includes tls.c and stands in for the
// loader's per-thread TLS slot with a __thread variable. "--bench" prints the cost of a call instead.

#define _GNU_SOURCE
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../src/libsystem_kernel/emulation/src/xnu_syscall/machdep/impl/tls.c"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); __atomic_fetch_add(&failures, 1, __ATOMIC_RELAXED); } } while (0)

static __thread void* loader_slot;

static unsigned long slot_offset(void)
{
	return (unsigned long)((uintptr_t)&loader_slot - (uintptr_t)__builtin_thread_pointer());
}

// What this copy's table holds for the calling thread, read the way sys_thread_get_tsd_base() always did
static void* table_value(void)
{
	long tid = current_tid();
	for (unsigned int step = 0, i = tsd_hash(tid); step < TSD_TABLE_SIZE; step++)
	{
		struct tsd_entry* e = &tsd_table[(i + step) & (TSD_TABLE_SIZE - 1)];
		if (e->tid == tid)
			return e->base ? e->base : tsd_zero_page;
		if (e->tid == 0)
			break;
	}
	return tsd_zero_page;
}

static struct tsd_entry* table_entry(void)
{
	long tid = current_tid();
	for (unsigned int step = 0, i = tsd_hash(tid); step < TSD_TABLE_SIZE; step++)
	{
		struct tsd_entry* e = &tsd_table[(i + step) & (TSD_TABLE_SIZE - 1)];
		if (e->tid == tid)
			return e;
	}
	return NULL;
}

// The slot and the table must agree for a thread that has set its base
static void expect_base(void* want, const char* what)
{
	CHECK(sys_thread_get_tsd_base() == want, "%s: get %p, want %p", what, sys_thread_get_tsd_base(), want);
	CHECK(table_value() == want, "%s: table %p, want %p", what, table_value(), want);
	CHECK(loader_slot == want, "%s: slot %p, want %p", what, loader_slot, want);
}

static int bases[512][8];

static pthread_barrier_t all_set;

static void* thread_main(void* arg)
{
	long n = (long)arg;
	void* base = bases[n];

	// the TLS block of a new thread is clear, whatever thread it replaces; while clear, get falls back to the table
	// (tsd_zero_page for a fresh thread pointer, matching the pre-existing table behavior on reused thread pointers)
	CHECK(loader_slot == NULL, "thread %ld: the slot of a new thread is %p", n, loader_slot);
	void* expected_unset = table_entry() ? table_value() : tsd_zero_page;
	CHECK(sys_thread_get_tsd_base() == expected_unset, "thread %ld: unset thread reads %p, want %p",
	      n, sys_thread_get_tsd_base(), expected_unset);

	sys_thread_set_tsd_base(base, 0);
	expect_base(base, "thread");
	pthread_barrier_wait(&all_set); // all threads are alive with their own base at the same time
	for (int i = 0; i < 1000; i++)
	{
		if (sys_thread_get_tsd_base() != base)
		{
			CHECK(0, "thread %ld: base changed to %p", n, sys_thread_get_tsd_base());
			break;
		}
	}
	pthread_barrier_wait(&all_set);
	return NULL;
}

static void* in_handler;
static void on_signal(int sig)
{
	in_handler = sys_thread_get_tsd_base();
}

static int bench(void)
{
	void* (*volatile get)(void) = sys_thread_get_tsd_base;
	void* base = bases[0];
	struct timespec t0, t1;
	const long n = 200000000;

	sys_thread_set_native_tsd_slot_offset(slot_offset());
	sys_thread_set_tsd_base(base, 0);
	for (int round = 0; round < 3; round++)
	{
		clock_gettime(CLOCK_MONOTONIC, &t0);
		void* sink = NULL;
		for (long i = 0; i < n; i++)
			sink = get();
		clock_gettime(CLOCK_MONOTONIC, &t1);
		printf("sys_thread_get_tsd_base: %.2f ns per call (%p)\n",
		       ((t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec)) / n, sink);
	}

	// the same read written out where it is used, as libsyscall's os/tsd.h does (sink keeps the loop honest)
	for (int round = 0; round < 3; round++)
	{
		clock_gettime(CLOCK_MONOTONIC, &t0);
		void* sink = NULL;
		for (long i = 0; i < n; i++)
		{
			unsigned long offset = sys_thread_get_native_tsd_slot_offset();
			void* b = offset != ~0UL ? __atomic_load_n((void* const*)((uintptr_t)__builtin_thread_pointer() + offset), __ATOMIC_RELAXED) : NULL;
			sink = b ? b : get();
		}
		clock_gettime(CLOCK_MONOTONIC, &t1);
		printf("inline read: %.2f ns per call (%p)\n",
		       ((t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec)) / n, sink);
	}
	return 0;
}

int main(int argc, char** argv)
{
	if (argc > 1 && strcmp(argv[1], "--bench") == 0)
		return bench();

	// Before the loader says where its slot is, only the table exists
	CHECK(sys_thread_get_tsd_base() == tsd_zero_page, "an unset thread reads %p", sys_thread_get_tsd_base());
	sys_thread_set_tsd_base(bases[0], 0);
	CHECK(sys_thread_get_tsd_base() == bases[0], "table only: %p", sys_thread_get_tsd_base());

	// The slot is published for the thread that announces it, with the base it already has
	sys_thread_set_native_tsd_slot_offset(slot_offset());
	CHECK(sys_thread_get_native_tsd_slot_offset() == slot_offset(), "offset not taken: %lu", sys_thread_get_native_tsd_slot_offset());
	expect_base(bases[0], "main after announcing the slot");
	sys_thread_set_tsd_base(bases[1], 0);
	expect_base(bases[1], "main after set");

	// Clearing the base clears the slot and returns the zero page until set again
	sys_thread_set_tsd_base(NULL, 0);
	CHECK(loader_slot == NULL, "cleared slot is %p", loader_slot);
	CHECK(sys_thread_get_tsd_base() == tsd_zero_page, "cleared base reads %p", sys_thread_get_tsd_base());
	sys_thread_set_tsd_base(bases[1], 0);
	expect_base(bases[1], "main after restore");

	// A read does not consult the table once the slot has the base
	struct tsd_entry* e = table_entry();
	CHECK(e != NULL, "main thread has no table entry");
	if (e)
	{
		void* saved = e->base;
		e->base = (void*)0xdead0;
		CHECK(sys_thread_get_tsd_base() == bases[1], "get consulted the table: %p", sys_thread_get_tsd_base());
		e->base = saved;
	}

	// many threads at once, each with its own base
	enum { THREADS = 200 };
	pthread_t th[THREADS];
	pthread_barrier_init(&all_set, NULL, THREADS);
	for (long i = 0; i < THREADS; i++)
	{
		if (pthread_create(&th[i], NULL, thread_main, (void*)(i + 2)) != 0)
		{
			printf("FAIL line %d: pthread_create %ld failed\n", __LINE__, i);
			return 1;
		}
	}
	for (int i = 0; i < THREADS; i++)
		pthread_join(th[i], NULL);

	// threads one after another, which reuse thread pointers
	for (long round = 0; round < 300; round++)
	{
		pthread_barrier_destroy(&all_set);
		pthread_barrier_init(&all_set, NULL, 1);
		pthread_t t;
		if (pthread_create(&t, NULL, thread_main, (void*)(round % 200 + 2)) != 0)
		{
			printf("FAIL line %d: pthread_create round %ld failed\n", __LINE__, round);
			return 1;
		}
		pthread_join(t, NULL);
	}

	// a signal handler runs on the thread and sees its base
	signal(SIGUSR1, on_signal);
	raise(SIGUSR1);
	CHECK(in_handler == bases[1], "in a signal handler: %p, want %p", in_handler, bases[1]);

	// a forked child keeps the base, and can change it
	fflush(stdout);
	pid_t pid = fork();
	if (pid == 0)
	{
		int before = __atomic_load_n(&failures, __ATOMIC_RELAXED);
		expect_base(bases[1], "fork child");
		sys_thread_set_tsd_base(bases[3], 0);
		expect_base(bases[3], "fork child after set");
		fflush(stdout);
		_exit(__atomic_load_n(&failures, __ATOMIC_RELAXED) != before);
	}
	CHECK(pid > 0, "fork failed");
	if (pid > 0)
	{
		int status = 0;
		CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
		      "fork child failed (status %d)", status);
	}
	expect_base(bases[1], "parent after fork");

	if (__atomic_load_n(&failures, __ATOMIC_RELAXED))
		return 1;
	printf("PASS tsd base slot\n");
	return 0;
}
