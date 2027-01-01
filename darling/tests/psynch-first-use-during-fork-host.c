/*
 * A first psynch call made while another thread is in fork() keeps the locks it takes.
 * Built by run-psynch-first-use-during-fork-host.sh around the production ksyn_lock(), ksyn_unlock(), ksyn_init(),
 * ksyn_prefork() and ksyn_postfork_parent(). The steps of the race are taken in order, so no luck is needed:
 *   1. a thread begins a fork, before the synchronizer is set up;
 *   2. another sets it up and takes the registry's lock, as a first call does;
 *   3. the first thread ends the fork, in the parent.
 * The lock must still be held then.
 */
#include <linux/futex.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <unistd.h>

typedef struct { uint32_t word; } ksyn_lock_t;

static void ksyn_futex_wait(uint32_t* addr, uint32_t expected) { syscall(SYS_futex, addr, FUTEX_WAIT_PRIVATE, expected, NULL, NULL, 0); }
static void ksyn_futex_wake(uint32_t* addr, int count) { syscall(SYS_futex, addr, FUTEX_WAKE_PRIVATE, count, NULL, NULL, 0); }
#define ksyn_cpu_relax() do { } while (0)

// what ksyn_init() sets up, as far as the fork's functions use it
struct ksyn_thread { int unused; };
struct ksyn_frame { int unused; };
typedef struct { ksyn_lock_t lock; } *zone_t;
static struct { ksyn_lock_t lock; } ksyn_zones[4];
static unsigned int ksyn_zone_count;
static zone_t ksyn_thread_zone, ksyn_frame_zone;
static ksyn_lock_t ksyn_registry_lock, ksyn_list_lock, ksyn_init_lock;
static ksyn_lock_t* pthread_list_mlock;
static void* ksyn_proc_pthhash;
static bool ksyn_initialized;
static zone_t zinit(size_t size, size_t max, size_t alloc, const char* name) { return (zone_t) &ksyn_zones[ksyn_zone_count++]; }
static void psynch_zoneinit(void) { zinit(0, 0, 0, ""); }
static void* current_proc(void) { return NULL; }
static void _pth_proc_hashinit(void* proc) { ksyn_proc_pthhash = &ksyn_zones; }

#include "ksyn.inc"

static bool holds;

static void* first_call(void* unused)
{
	ksyn_init();
	ksyn_lock(&ksyn_registry_lock);
	__atomic_store_n(&holds, true, __ATOMIC_RELEASE);
	return unused; // (still holding it)
}

static bool all_free(void)
{
	bool held = ksyn_registry_lock.word || ksyn_list_lock.word || ksyn_init_lock.word;
	for (unsigned int i = 0; i < ksyn_zone_count; i++)
		held |= ksyn_zones[i].lock.word != 0;
	return !held;
}

int main(void)
{
	int failed = 0;
	pthread_t thread;

	ksyn_prefork();
	pthread_create(&thread, NULL, first_call, NULL);
	// it takes the lock, or is kept waiting for the fork to end
	for (int i = 0; i < 200 && !__atomic_load_n(&holds, __ATOMIC_ACQUIRE); i++)
		usleep(1000);
	ksyn_postfork_parent();
	pthread_join(thread, NULL);
	if (ksyn_registry_lock.word == 0)
	{
		puts("FAIL: the end of the fork released a lock another thread holds");
		failed = 1;
	}
	ksyn_registry_lock.word = 0;

	// a fork once it is set up takes the locks, and releases them all
	ksyn_prefork();
	if (ksyn_registry_lock.word == 0 || ksyn_list_lock.word == 0 || ksyn_zones[0].lock.word == 0)
	{
		puts("FAIL: a fork does not hold the locks");
		failed = 1;
	}
	ksyn_postfork_parent();
	if (!all_free())
	{
		puts("FAIL: a fork leaves a lock held");
		failed = 1;
	}
	if (!failed)
		puts("PASS psynch-first-use-during-fork");
	return failed;
}
