// Copyright (C) 2026 Lubos Dolezel
//
// ARM_DEBUG_STATE64 of another thread that handles signals or shares a lock word meanwhile (arm64 only).
//
// 1. A thread gets a watchpoint while its signal handler runs: the handler's own store triggers it, and after the next
//    arming in the handler, so does a store of the interrupted code. Then the same after the handler was left with
//    siglongjmp().
// 2. A thread raises signals all the time while another one arms its watchpoint 1000 times. Every time, one of the
//    next stores has to trigger it, wherever the thread was.
// 3. A thread with a watchpoint on other memory increments a counter with LDAXR/STLXR and with CASAL while another
//    thread does the same. Both come to an end, and no increment is lost.
//
// The debug registers belong to the thread and not to the code it runs (ARM Architecture Reference Manual; XNU keeps them
// in the machine-dependent part of the thread), so that signal handlers have them too. Not compared with a macOS run.
#include <mach/mach.h>
#include <mach/exception.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NAME "debug registers of a thread with signals and shared locks"

#if defined(__arm64__) && !defined(__arm64e__)

#pragma pack(4)
typedef struct {
	mach_msg_header_t head;
	mach_msg_body_t body;
	mach_msg_port_descriptor_t thread, task;
	NDR_record_t ndr;
	exception_type_t exception;
	mach_msg_type_number_t code_count;
	int64_t code[2];
	mach_msg_trailer_t trailer;
} request_t;
typedef struct {
	mach_msg_header_t head;
	NDR_record_t ndr;
	kern_return_t ret;
} reply_t;
#pragma pack()

enum { ROUNDS = 1000, INCREMENTS = 20000 };

static mach_port_t port;
static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED); } } while (0)

static volatile uint64_t word __attribute__((aligned(64))), other __attribute__((aligned(64)));
static uint64_t counter __attribute__((aligned(64)));
static int hits, stage, stop;
static uint64_t loops;
static sigjmp_buf jump;

static int load(int* p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
static void store(int* p, int v) { __atomic_store_n(p, v, __ATOMIC_SEQ_CST); }
static void wait_for(int* p, int v) { while (load(p) != v) usleep(100); }

static void watch(thread_act_t thread, volatile void* address)
{
	arm_debug_state64_t state;
	memset(&state, 0, sizeof(state));
	if (address) {
		state.__wvr[1] = (uintptr_t)address;
		state.__wcr[1] = 1 | 2 << 1 | 2 << 3 | 0xff << 5; // enabled, EL0, stores, all eight bytes
	}
	kern_return_t kr = thread_set_state(thread, ARM_DEBUG_STATE64, (thread_state_t)&state, ARM_DEBUG_STATE64_COUNT);
	if (kr != KERN_SUCCESS) {
		printf("FAIL: thread_set_state: %d\nFAIL " NAME "\n", kr);
		exit(1);
	}
}

// the debugger: disarms the thread and lets it go on
static void* debugger(void* arg)
{
	for (;;) {
		request_t request;
		if (mach_msg(&request.head, MACH_RCV_MSG, 0, sizeof(request), port, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL) != KERN_SUCCESS)
			exit(1);
		CHECK(request.exception == EXC_BREAKPOINT && request.code[0] == 0x102 && request.code[1] == (int64_t)(uintptr_t)&word,
			"exception %d, codes %#llx %#llx", request.exception, request.code[0], request.code[1]);
		watch(request.thread.name, NULL);
		mach_port_deallocate(mach_task_self(), request.thread.name);
		mach_port_deallocate(mach_task_self(), request.task.name);
		__atomic_add_fetch(&hits, 1, __ATOMIC_SEQ_CST);

		reply_t reply;
		memset(&reply, 0, sizeof(reply));
		reply.head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(request.head.msgh_bits), 0);
		reply.head.msgh_size = sizeof(reply);
		reply.head.msgh_remote_port = request.head.msgh_remote_port;
		reply.head.msgh_id = request.head.msgh_id + 100;
		reply.ndr = NDR_record;
		mach_msg(&reply.head, MACH_SEND_MSG, sizeof(reply), 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
	}
	return arg;
}

static void in_handler(int signum)
{
	store(&stage, 1); // armed now
	wait_for(&stage, 2);
	word++;
	CHECK(load(&hits) == (signum == SIGUSR1 ? 1 : 3), "a store in the handler: %d hits", load(&hits));
	store(&stage, 3); // and again
	wait_for(&stage, 4);
	if (signum == SIGUSR2)
		siglongjmp(jump, 1);
}

static void* with_handler(void* arg)
{
	raise(SIGUSR1);
	word++;
	CHECK(load(&hits) == 2, "a store after the handler: %d hits", load(&hits));
	if (!sigsetjmp(jump, 1))
		raise(SIGUSR2);
	word++;
	CHECK(load(&hits) == 4, "a store after siglongjmp() out of the handler: %d hits", load(&hits));
	return arg;
}

static void nothing(int signum) { (void)signum; }

static void* raises(void* arg)
{
	while (!load(&stop)) {
		raise(SIGUSR1);
		word++;
		__atomic_add_fetch(&loops, 1, __ATOMIC_SEQ_CST);
	}
	return arg;
}

static void* increments(void* arg)
{
	if (arg)
		wait_for(&stage, 5);
	for (int i = 0; i < INCREMENTS; ++i) {
		uint64_t value;
		uint32_t failed;
		__asm__ volatile("1: ldaxr %0, [%2]\nadd %0, %0, #1\nstlxr %w1, %0, [%2]\ncbnz %w1, 1b"
			: "=&r"(value), "=&r"(failed) : "r"(&counter) : "memory");
		uint64_t seen = __atomic_load_n(&counter, __ATOMIC_RELAXED), expected;
		do {
			expected = seen;
			__asm__ volatile(".arch_extension lse\ncasal %0, %1, [%2]" : "+r"(seen) : "r"(expected + 1), "r"(&counter) : "memory");
		} while (seen != expected);
	}
	return arg;
}

static void timed_out(int signum)
{
	(void)signum;
	static const char message[] = "FAIL: timed out\nFAIL " NAME "\n";
	write(1, message, sizeof(message) - 1);
	_exit(1);
}

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	signal(SIGALRM, timed_out);
	alarm(100);
	mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
	mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);
	task_set_exception_ports(mach_task_self(), EXC_MASK_BREAKPOINT, port, EXCEPTION_DEFAULT | MACH_EXCEPTION_CODES, THREAD_STATE_NONE);
	pthread_t handler, thread, second;
	pthread_create(&handler, NULL, debugger, NULL);

	signal(SIGUSR1, in_handler);
	signal(SIGUSR2, in_handler);
	pthread_create(&thread, NULL, with_handler, NULL);
	for (int i = 0; i < 2; ++i) {
		wait_for(&stage, 1);
		watch(pthread_mach_thread_np(thread), &word);
		store(&stage, 2);
		wait_for(&stage, 3);
		watch(pthread_mach_thread_np(thread), &word);
		store(&stage, 4);
	}
	pthread_join(thread, NULL);
	CHECK(load(&hits) == 4 && word == 4, "handlers: %d hits, %llu stores, expected 4 and 4", load(&hits), word);

	signal(SIGUSR1, nothing);
	pthread_create(&thread, NULL, raises, NULL);
	int missed = 0;
	for (int i = 0; i < ROUNDS; ++i) {
		const int before = load(&hits);
		watch(pthread_mach_thread_np(thread), &word);
		const uint64_t loop = __atomic_load_n(&loops, __ATOMIC_SEQ_CST);
		// two more stores begin and end after this point
		while (__atomic_load_n(&loops, __ATOMIC_SEQ_CST) < loop + 3 && load(&hits) == before)
			sched_yield();
		if (load(&hits) == before) {
			missed++;
			watch(pthread_mach_thread_np(thread), NULL);
		}
	}
	store(&stop, 1);
	pthread_join(thread, NULL);
	CHECK(missed == 0, "%d of %d watchpoints were missed", missed, ROUNDS);

	pthread_create(&thread, NULL, increments, (void*)1);
	watch(pthread_mach_thread_np(thread), &other);
	pthread_create(&second, NULL, increments, NULL);
	store(&stage, 5);
	pthread_join(thread, NULL);
	pthread_join(second, NULL);
	CHECK(counter == 4 * INCREMENTS, "the counter is %llu, expected %d", counter, 4 * INCREMENTS);

	printf("%s " NAME "\n", failures ? "FAIL" : "PASS");
	return failures != 0;
}

#else

int main(void)
{
	printf("note: ARM_DEBUG_STATE64 is arm64 only\nPASS " NAME "\n");
	return 0;
}

#endif
