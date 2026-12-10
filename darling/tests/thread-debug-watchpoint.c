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

// Hardware watchpoints and breakpoints armed through the x86 debug state (dr0-dr3, dr7), as a debugger arms them.
// A worker thread makes the accesses; an exception port catches EXC_BREAKPOINT, reads the thread's dr6 and clears it,
// as a debugger does. Checked: the exception codes (EXC_I386_SGL, subcode 0) and the dr6 value; write and read/write
// conditions; lengths 1, 2, 4 and 8; several slots; that the state belongs to one thread; task-wide state for new
// threads; an execute breakpoint; that clearing dr7 disarms; what thread_set_state refuses. In Darling, arming needs
// a host that lets darlingserver open perf hardware breakpoint events (kernel.perf_event_paranoid 2 or lower);
// elsewhere the first check fails.

#include <mach/mach.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__x86_64__)
#define DEBUG_FLAVOR x86_DEBUG_STATE64
#define DEBUG_COUNT x86_DEBUG_STATE64_COUNT
typedef x86_debug_state64_t debug_state_t;
typedef uint64_t dreg_t;
#elif defined(__i386__)
#define DEBUG_FLAVOR x86_DEBUG_STATE32
#define DEBUG_COUNT x86_DEBUG_STATE32_COUNT
typedef x86_debug_state32_t debug_state_t;
typedef uint32_t dreg_t;
#else
#error x86 only
#endif

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL: " __VA_ARGS__); printf("\n"); failures++; } } while (0)

// what the exception handler saw
static _Atomic int exc_count;
static int last_exception;
static int64_t last_code[2];
static dreg_t last_dr6;
static uintptr_t last_pc;
static mach_port_t exc_port;

// MIG lays its messages out with 4-byte packing
#pragma pack(push, 4)
typedef struct {
	mach_msg_header_t head;
	mach_msg_body_t body;
	mach_msg_port_descriptor_t thread;
	mach_msg_port_descriptor_t task;
	NDR_record_t ndr;
	exception_type_t exception;
	mach_msg_type_number_t code_count;
	int64_t code[2];
	char trailer[64];
} exc_request_t;

typedef struct {
	mach_msg_header_t head;
	NDR_record_t ndr;
	kern_return_t ret;
} exc_reply_t;
#pragma pack(pop)

// slots of an execute breakpoint disarmed by the handler, so the thread can go on
static _Atomic int disarm_on_hit;

static void* exception_server(void* arg)
{
	(void) arg;
	for (;;) {
		exc_request_t req;
		memset(&req, 0, sizeof(req));
		if (mach_msg(&req.head, MACH_RCV_MSG, 0, sizeof(req), exc_port, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL) != KERN_SUCCESS)
			continue;
		thread_act_t thread = req.thread.name;
		debug_state_t ds;
		mach_msg_type_number_t count = DEBUG_COUNT;
		thread_get_state(thread, DEBUG_FLAVOR, (thread_state_t) &ds, &count);
		last_dr6 = ds.__dr6;
#if defined(__x86_64__)
		x86_thread_state64_t ts;
		count = x86_THREAD_STATE64_COUNT;
		thread_get_state(thread, x86_THREAD_STATE64, (thread_state_t) &ts, &count);
		last_pc = ts.__rip;
#else
		x86_thread_state32_t ts;
		count = x86_THREAD_STATE32_COUNT;
		thread_get_state(thread, x86_THREAD_STATE32, (thread_state_t) &ts, &count);
		last_pc = ts.__eip;
#endif
		last_exception = req.exception;
		last_code[0] = req.code_count > 0 ? req.code[0] : -1;
		last_code[1] = req.code_count > 1 ? req.code[1] : -1;
		// a debugger clears dr6 after it has read which breakpoint hit
		ds.__dr6 = 0;
		if (atomic_load(&disarm_on_hit))
			ds.__dr7 = 0;
		thread_set_state(thread, DEBUG_FLAVOR, (thread_state_t) &ds, DEBUG_COUNT);
		mach_port_deallocate(mach_task_self(), req.thread.name);
		mach_port_deallocate(mach_task_self(), req.task.name);
		atomic_fetch_add(&exc_count, 1);

		exc_reply_t reply;
		memset(&reply, 0, sizeof(reply));
		reply.head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(req.head.msgh_bits), 0);
		reply.head.msgh_remote_port = req.head.msgh_remote_port;
		reply.head.msgh_size = sizeof(reply);
		reply.head.msgh_id = req.head.msgh_id + 100;
		reply.ndr = NDR_record;
		reply.ret = KERN_SUCCESS;
		mach_msg(&reply.head, MACH_SEND_MSG, sizeof(reply), 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
	}
	return NULL;
}

// the worker runs one action at a time
static volatile uint64_t data[8] __attribute__((aligned(64)));
static void (* _Atomic action)(void);
static _Atomic int action_done;

static void* worker(void* arg)
{
	(void) arg;
	for (;;) {
		void (*fn)(void) = atomic_load(&action);
		if (fn == NULL) {
			usleep(1000);
			continue;
		}
		fn();
		atomic_store(&action, NULL);
		atomic_store(&action_done, 1);
	}
	return NULL;
}

static void run_on_worker(void (*fn)(void))
{
	atomic_store(&action_done, 0);
	atomic_store(&action, fn);
	for (int i = 0; i < 5000 && !atomic_load(&action_done); i++)
		usleep(1000);
	if (!atomic_load(&action_done)) {
		printf("FAIL: the worker did not finish its action (stuck in an exception?)\n");
		exit(1);
	}
}

// 8-byte accesses in one instruction (i386 code would otherwise make two 4-byte ones, each a hit)
static void read_quad(volatile uint64_t* p)
{
#if defined(__i386__)
	__asm__ volatile("movq %0, %%xmm0" : : "m"(*p) : "xmm0");
#else
	(void) *p;
#endif
}

static void write_quad(volatile uint64_t* p, uint64_t value)
{
#if defined(__i386__)
	__asm__ volatile("movq %1, %%xmm0\n\tmovq %%xmm0, %0" : "=m"(*p) : "m"(value) : "xmm0");
#else
	*p = value;
#endif
}

static void write_word1(void) { *(volatile uint32_t*) &data[1] = 0x1234; }
static void read_word1(void) { (void) *(volatile uint32_t*) &data[1]; }
static void read_quad2(void) { read_quad(&data[2]); }
static void write_byte_at(int off) { ((volatile uint8_t*) &data[3])[off] = 0x55; }
static void write_byte0(void) { write_byte_at(0); }
static void write_byte1(void) { write_byte_at(1); }
static void write_byte2(void) { write_byte_at(2); }
static void write_byte3(void) { write_byte_at(3); }
static void write_quad4(void) { write_quad(&data[4], 7); }
static void write_quad5(void) { write_quad(&data[5], 9); }
static __attribute__((noinline)) void exec_target(void) { __asm__ volatile("nop"); }
static void call_exec_target(void) { exec_target(); }

static thread_act_t worker_thread;

// dr7 for one slot: local enable, the condition (rw: 0 execute, 1 write, 3 read/write) and the length (1, 2, 4, 8)
static dreg_t dr7_slot(int slot, int rw, int len)
{
	int len_bits = len == 1 ? 0 : len == 2 ? 1 : len == 8 ? 2 : 3;
	if (rw == 0)
		len_bits = 0;
	return ((dreg_t) 1 << (slot * 2)) | ((dreg_t) rw << (16 + slot * 4)) | ((dreg_t) len_bits << (18 + slot * 4));
}

static kern_return_t arm(thread_act_t thread, int slot, uintptr_t addr, dreg_t dr7)
{
	debug_state_t ds;
	memset(&ds, 0, sizeof(ds));
	(&ds.__dr0)[slot] = addr;
	ds.__dr7 = dr7;
	return thread_set_state(thread, DEBUG_FLAVOR, (thread_state_t) &ds, DEBUG_COUNT);
}

static void disarm(thread_act_t thread)
{
	debug_state_t ds;
	memset(&ds, 0, sizeof(ds));
	thread_set_state(thread, DEBUG_FLAVOR, (thread_state_t) &ds, DEBUG_COUNT);
}

// runs fn on the worker and returns the number of exceptions it raised
static int hits_of(void (*fn)(void))
{
	int before = atomic_load(&exc_count);
	last_exception = 0;
	last_code[0] = last_code[1] = -1;
	last_dr6 = 0;
	run_on_worker(fn);
	return atomic_load(&exc_count) - before;
}

static void check_hit(const char* what, int hits, int slot)
{
	CHECK(hits == 1, "%s: %d exceptions, want 1", what, hits);
	if (hits != 1)
		return;
	CHECK(last_exception == EXC_BREAKPOINT, "%s: exception %d, want EXC_BREAKPOINT", what, last_exception);
	CHECK(last_code[0] == EXC_I386_SGL && last_code[1] == 0, "%s: codes %lld %lld, want EXC_I386_SGL 0", what,
		(long long) last_code[0], (long long) last_code[1]);
	CHECK((last_dr6 & 0xf) == (1u << slot), "%s: dr6 0x%llx, want B%d alone", what, (unsigned long long) last_dr6, slot);
	CHECK((last_dr6 & 0xffff0ff0) == 0xffff0ff0 && (last_dr6 & 0xf000) == 0, "%s: dr6 0x%llx, want 0xffff0ff0 | B%d",
		what, (unsigned long long) last_dr6, slot);
}

static int new_thread_hit;
static void* new_thread_body(void* arg)
{
	(void) arg;
	write_quad5();
	return NULL;
}

int main(void)
{
	pthread_t t;
	pthread_create(&t, NULL, worker, NULL);
	worker_thread = pthread_mach_thread_np(t);

	mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &exc_port);
	mach_port_insert_right(mach_task_self(), exc_port, exc_port, MACH_MSG_TYPE_MAKE_SEND);
	task_set_exception_ports(mach_task_self(), EXC_MASK_BREAKPOINT, exc_port,
		(exception_behavior_t)(EXCEPTION_DEFAULT | MACH_EXCEPTION_CODES), THREAD_STATE_NONE);
	pthread_t server;
	pthread_create(&server, NULL, exception_server, NULL);

	kern_return_t kr = arm(worker_thread, 0, (uintptr_t) &data[1], dr7_slot(0, 1, 4));
	if (kr != KERN_SUCCESS) {
		printf("FAIL: arming a watchpoint failed (kr %d)\n", kr);
		return 1;
	}

	// write watchpoint: a write hits, a read does not
	check_hit("write, length 4", hits_of(write_word1), 0);
	CHECK(*(volatile uint32_t*) &data[1] == 0x1234, "the watched write did not take effect");
	CHECK(last_pc != 0, "no pc");
	CHECK(hits_of(read_word1) == 0, "a read hit a write watchpoint");
	// still armed after a hit
	check_hit("write again", hits_of(write_word1), 0);

	// read/write watchpoint, length 8, slot 2: a read hits
	disarm(worker_thread);
	CHECK(arm(worker_thread, 2, (uintptr_t) &data[2], dr7_slot(2, 3, 8)) == KERN_SUCCESS, "arming slot 2 failed");
	check_hit("read, read/write length 8", hits_of(read_quad2), 2);

	// lengths 1 and 2: only bytes inside the range hit
	disarm(worker_thread);
	CHECK(arm(worker_thread, 1, (uintptr_t) &data[3] + 1, dr7_slot(1, 1, 1)) == KERN_SUCCESS, "arming length 1 failed");
	CHECK(hits_of(write_byte0) == 0, "length 1: the byte before hit");
	check_hit("length 1", hits_of(write_byte1), 1);
	CHECK(hits_of(write_byte2) == 0, "length 1: the byte after hit");
	disarm(worker_thread);
	CHECK(arm(worker_thread, 3, (uintptr_t) &data[3] + 2, dr7_slot(3, 1, 2)) == KERN_SUCCESS, "arming length 2 failed");
	CHECK(hits_of(write_byte1) == 0, "length 2: the byte before hit");
	check_hit("length 2, first byte", hits_of(write_byte2), 3);
	check_hit("length 2, second byte", hits_of(write_byte3), 3);

	// several slots at once: dr6 names the one that hit
	{
		debug_state_t ds;
		memset(&ds, 0, sizeof(ds));
		ds.__dr0 = (uintptr_t) &data[1];
		ds.__dr1 = (uintptr_t) &data[4];
		ds.__dr3 = (uintptr_t) &data[2];
		ds.__dr7 = dr7_slot(0, 1, 4) | dr7_slot(1, 1, 8) | dr7_slot(3, 3, 8);
		CHECK(thread_set_state(worker_thread, DEBUG_FLAVOR, (thread_state_t) &ds, DEBUG_COUNT) == KERN_SUCCESS,
			"arming three slots failed");
		check_hit("three slots, the second", hits_of(write_quad4), 1);
		check_hit("three slots, the fourth", hits_of(read_quad2), 3);
		check_hit("three slots, the first", hits_of(write_word1), 0);
	}

	// the state belongs to the thread: the same access on another thread does not hit
	{
		int before = atomic_load(&exc_count);
		write_quad4();
		CHECK(atomic_load(&exc_count) == before, "a watchpoint of the worker hit in the main thread");
	}

	// clearing dr7 disarms
	disarm(worker_thread);
	CHECK(hits_of(write_quad4) == 0, "a disarmed watchpoint hit");

	// execute breakpoint (length 0): the exception comes before the instruction runs
	CHECK(arm(worker_thread, 0, (uintptr_t) exec_target, dr7_slot(0, 0, 1)) == KERN_SUCCESS, "arming an execute breakpoint failed");
	atomic_store(&disarm_on_hit, 1);
	check_hit("execute", hits_of(call_exec_target), 0);
	CHECK(last_pc == (uintptr_t) exec_target, "execute: pc %p, want %p", (void*) last_pc, (void*) exec_target);
	atomic_store(&disarm_on_hit, 0);

	// task-wide state: a thread created afterwards starts with it
	{
		debug_state_t ds;
		memset(&ds, 0, sizeof(ds));
		ds.__dr0 = (uintptr_t) &data[5];
		ds.__dr7 = dr7_slot(0, 1, 8);
		kr = task_set_state(mach_task_self(), DEBUG_FLAVOR, (thread_state_t) &ds, DEBUG_COUNT);
		CHECK(kr == KERN_SUCCESS, "task_set_state: kr=%d", kr);
		memset(&ds, 0, sizeof(ds));
		mach_msg_type_number_t count = DEBUG_COUNT;
		kr = task_get_state(mach_task_self(), DEBUG_FLAVOR, (thread_state_t) &ds, &count);
		CHECK(kr == KERN_SUCCESS && ds.__dr0 == (uintptr_t) &data[5] && (ds.__dr7 & 0xff) == 1,
			"task_get_state: kr=%d dr0 %llx dr7 %llx", kr, (unsigned long long) ds.__dr0, (unsigned long long) ds.__dr7);
		int before = atomic_load(&exc_count);
		pthread_t n;
		pthread_create(&n, NULL, new_thread_body, NULL);
		pthread_join(n, NULL);
		new_thread_hit = atomic_load(&exc_count) - before;
		CHECK(new_thread_hit == 1, "task-wide watchpoint in a new thread: %d exceptions, want 1", new_thread_hit);
		CHECK(last_exception == EXC_BREAKPOINT && last_code[0] == EXC_I386_SGL && (last_dr6 & 0xf) == 1,
			"task-wide hit: exception %d code %lld dr6 0x%llx", last_exception, (long long) last_code[0], (unsigned long long) last_dr6);
		// existing threads are not changed
		CHECK(hits_of(write_quad5) == 0, "task-wide state changed an existing thread");
		memset(&ds, 0, sizeof(ds));
		task_set_state(mach_task_self(), DEBUG_FLAVOR, (thread_state_t) &ds, DEBUG_COUNT);
	}

	// what thread_set_state refuses: the I/O condition (RW=10), also in a disabled slot, and (64-bit) an enabled
	// address beyond the user address space; an unaligned address is kept as given
	{
		debug_state_t ds;
		memset(&ds, 0, sizeof(ds));
		ds.__dr0 = (uintptr_t) &data[1];
		ds.__dr7 = dr7_slot(0, 2, 4);
		kr = thread_set_state(worker_thread, DEBUG_FLAVOR, (thread_state_t) &ds, DEBUG_COUNT);
		CHECK(kr == KERN_INVALID_ARGUMENT, "the I/O condition: kr %d, want KERN_INVALID_ARGUMENT", kr);
		ds.__dr7 = dr7_slot(0, 2, 4) & ~(dreg_t) 3;
		kr = thread_set_state(worker_thread, DEBUG_FLAVOR, (thread_state_t) &ds, DEBUG_COUNT);
		CHECK(kr == KERN_INVALID_ARGUMENT, "the I/O condition in a disabled slot: kr %d, want KERN_INVALID_ARGUMENT", kr);
#if defined(__x86_64__)
		ds.__dr0 = 0x7ffffffff000ULL;
		ds.__dr7 = dr7_slot(0, 1, 4);
		kr = thread_set_state(worker_thread, DEBUG_FLAVOR, (thread_state_t) &ds, DEBUG_COUNT);
		CHECK(kr == KERN_INVALID_ARGUMENT, "an address beyond the user address space: kr %d, want KERN_INVALID_ARGUMENT", kr);
#endif
		ds.__dr0 = (uintptr_t) &data[1] + 1;
		ds.__dr7 = dr7_slot(0, 1, 4);
		kr = thread_set_state(worker_thread, DEBUG_FLAVOR, (thread_state_t) &ds, DEBUG_COUNT);
		CHECK(kr == KERN_SUCCESS, "an unaligned address: kr %d", kr);
		memset(&ds, 0, sizeof(ds));
		mach_msg_type_number_t count = DEBUG_COUNT;
		kr = thread_get_state(worker_thread, DEBUG_FLAVOR, (thread_state_t) &ds, &count);
		CHECK(kr == KERN_SUCCESS && ds.__dr0 == (uintptr_t) &data[1] + 1 && (ds.__dr7 & 3) == 1,
			"an unaligned address reads back as kr %d dr0 %llx dr7 %llx", kr, (unsigned long long) ds.__dr0,
			(unsigned long long) ds.__dr7);
		disarm(worker_thread);
	}

	if (failures == 0)
		printf("PASS: hardware watchpoints and breakpoints through the debug state\n");
	else
		printf("%d failure(s)\n", failures);
	return failures != 0;
}
