// thread_set_state() / thread_get_state() with ARM_DEBUG_STATE64: hardware breakpoints and watchpoints (arm64 only).
//
// A thread arms its own hardware breakpoint and watchpoints through thread_set_state(mach_thread_self(), ARM_DEBUG_STATE64, ...)
// and a handler thread receives the exception on the thread's exception port, as a debugger does. The handler disarms the
// register that triggered (thread_set_state on the faulting thread) and replies KERN_SUCCESS, and the thread carries on.
//
// The expected values come from XNU's public source (osfmk/arm64/status.c, machine_thread_set_state() for ARM_DEBUG_STATE64:
// validation and masking of the registers; osfmk/arm64/sleh.c, handle_breakpoint() and handle_watchpoint(): EXC_BREAKPOINT with
// code EXC_ARM_BREAKPOINT and the pc, or code EXC_ARM_DA_DEBUG and the accessed address) and the ARM Architecture Reference
// Manual (DBGBCR<n>_EL1, DBGWCR<n>_EL1 fields). They have not been compared with a macOS run.
#include <mach/mach.h>
#include <mach/mach_error.h>
#include <mach/exception.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

// DBGBCR<n>_EL1 and DBGWCR<n>_EL1
#define CR_ENABLE (1ull << 0)
#define CR_PMC_EL0 (2ull << 1)
#define CR_LOAD (1ull << 3)
#define CR_STORE (2ull << 3)
#define CR_BAS(mask) ((uint64_t)(mask) << 5)
#define CR_HMC (1ull << 13)
#define CR_SSC (3ull << 14)
#define CR_LINKED (1ull << 20)
#define BCR_CONTEXT_ID (1ull << 21)

#define NSLOTS 16
// the exceptions the test expects, one per triggered register
#define EXPECTED_EXCEPTIONS 4

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED); } } while (0)

static mach_port_t port;
static mach_port_t self_thread;

static struct {
	exception_type_t exception;
	mach_msg_type_number_t code_count;
	int64_t code[2];
	mach_port_t thread;
} seen[EXPECTED_EXCEPTIONS];
static volatile int seen_count;

static volatile uint32_t words[2] __attribute__((aligned(8)));

__attribute__((noinline, used)) static int target_function(int x) {
	__asm__ volatile("" ::: "memory");
	return x + 1;
}

static kern_return_t get_debug_state(thread_act_t thread, arm_debug_state64_t* state) {
	mach_msg_type_number_t count = ARM_DEBUG_STATE64_COUNT;
	memset(state, 0xee, sizeof(*state));
	return thread_get_state(thread, ARM_DEBUG_STATE64, (thread_state_t)state, &count);
}

static kern_return_t set_debug_state(thread_act_t thread, const arm_debug_state64_t* state) {
	return thread_set_state(thread, ARM_DEBUG_STATE64, (thread_state_t)state, ARM_DEBUG_STATE64_COUNT);
}

static int state_is_zero(const arm_debug_state64_t* s) {
	const uint64_t* q = (const uint64_t*)s;
	for (size_t i = 0; i < sizeof(*s) / sizeof(*q); ++i)
		if (q[i])
			return 0;
	return 1;
}

static void arm_or_fail(const arm_debug_state64_t* state, const char* what) {
	kern_return_t kr = set_debug_state(self_thread, state);
	CHECK(kr == KERN_SUCCESS, "arm %s: %s (%d)", what, mach_error_string(kr), kr);
	if (kr != KERN_SUCCESS) {
		printf("FAIL exception delivery of hardware breakpoints and watchpoints\n");
		exit(1);
	}
}

// the debugger: for each exception, record it, disarm every register of the faulting thread and let it continue
static void* handler(void* arg) {
	for (int n = 0; n < EXPECTED_EXCEPTIONS; ++n) {
		request_t req;
		kern_return_t kr = mach_msg(&req.head, MACH_RCV_MSG, 0, sizeof req, port, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
		CHECK(kr == KERN_SUCCESS, "mach_msg receive: %s", mach_error_string(kr));
		if (kr != KERN_SUCCESS)
			exit(1);

		seen[n].exception = req.exception;
		seen[n].code_count = req.code_count;
		seen[n].code[0] = req.code_count > 0 ? req.code[0] : 0;
		seen[n].code[1] = req.code_count > 1 ? req.code[1] : 0;
		seen[n].thread = req.thread.name;

		// a debugger keeps the state it read and writes it back with the register disarmed
		arm_debug_state64_t state;
		kr = get_debug_state(req.thread.name, &state);
		CHECK(kr == KERN_SUCCESS, "thread_get_state of the stopped thread: %s", mach_error_string(kr));
		CHECK(!state_is_zero(&state), "exception %d: the register that triggered is not armed in the state read back", n);
		memset(&state, 0, sizeof(state));
		kr = set_debug_state(req.thread.name, &state);
		CHECK(kr == KERN_SUCCESS, "thread_set_state (disarm) of the stopped thread: %s", mach_error_string(kr));

		__atomic_store_n(&seen_count, n + 1, __ATOMIC_RELEASE);

		reply_t rep;
		memset(&rep, 0, sizeof(rep));
		rep.head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(req.head.msgh_bits), 0);
		rep.head.msgh_size = sizeof rep;
		rep.head.msgh_remote_port = req.head.msgh_remote_port;
		rep.head.msgh_id = req.head.msgh_id + 100;
		rep.ndr = NDR_record;
		rep.ret = KERN_SUCCESS;
		kr = mach_msg(&rep.head, MACH_SEND_MSG, sizeof rep, 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
		CHECK(kr == KERN_SUCCESS, "mach_msg reply: %s", mach_error_string(kr));
	}
	return NULL;
}

static void timed_out(int sig) {
	static const char msg[] = "FAIL: timed out\nFAIL exception delivery of hardware breakpoints and watchpoints\n";
	write(1, msg, sizeof(msg) - 1);
	_exit(1);
}

static int exceptions(void) {
	return __atomic_load_n(&seen_count, __ATOMIC_ACQUIRE);
}

static void check_exception(int n, int64_t code0, int64_t code1, const char* what) {
	CHECK(exceptions() > n, "%s: no exception (seen %d)", what, exceptions());
	if (exceptions() <= n)
		return;
	CHECK(seen[n].exception == EXC_BREAKPOINT, "%s: exception %d, expected EXC_BREAKPOINT (%d)", what, seen[n].exception, EXC_BREAKPOINT);
	CHECK(seen[n].code_count == 2, "%s: %u codes, expected 2", what, seen[n].code_count);
	CHECK(seen[n].code[0] == code0, "%s: code[0] %#llx, expected %#llx", what, (long long)seen[n].code[0], (long long)code0);
	CHECK(seen[n].code[1] == code1, "%s: code[1] %#llx, expected %#llx", what, (long long)seen[n].code[1], (long long)code1);
	CHECK(seen[n].thread == self_thread, "%s: the exception is for thread port %u, expected %u", what, seen[n].thread, self_thread);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	signal(SIGALRM, timed_out);
	alarm(20);

	self_thread = mach_thread_self();
	arm_debug_state64_t state, back;

	// a thread has nothing armed
	kern_return_t kr = get_debug_state(self_thread, &back);
	CHECK(kr == KERN_SUCCESS, "initial get: %s", mach_error_string(kr));
	CHECK(state_is_zero(&back), "initial state is not zero");

	// the registers are validated: no context ID breakpoints, no linked breakpoints or watchpoints, a count of exactly the state
	memset(&state, 0, sizeof(state));
	state.__bcr[2] = BCR_CONTEXT_ID;
	kr = set_debug_state(self_thread, &state);
	CHECK(kr == KERN_PROTECTION_FAILURE, "context ID breakpoint: kr=%d, expected %d", kr, KERN_PROTECTION_FAILURE);
	memset(&state, 0, sizeof(state));
	state.__bcr[0] = CR_LINKED;
	kr = set_debug_state(self_thread, &state);
	CHECK(kr == KERN_PROTECTION_FAILURE, "linked breakpoint: kr=%d, expected %d", kr, KERN_PROTECTION_FAILURE);
	memset(&state, 0, sizeof(state));
	state.__wcr[15] = CR_LINKED;
	kr = set_debug_state(self_thread, &state);
	CHECK(kr == KERN_PROTECTION_FAILURE, "linked watchpoint: kr=%d, expected %d", kr, KERN_PROTECTION_FAILURE);
	memset(&state, 0, sizeof(state));
	kr = thread_set_state(self_thread, ARM_DEBUG_STATE64, (thread_state_t)&state, ARM_DEBUG_STATE64_COUNT - 1);
	CHECK(kr == KERN_INVALID_ARGUMENT, "short count: kr=%d, expected %d", kr, KERN_INVALID_ARGUMENT);
	kr = get_debug_state(self_thread, &back);
	CHECK(kr == KERN_SUCCESS && state_is_zero(&back), "a refused state changed the thread's state");

	// registers with nothing enabled are not kept
	memset(&state, 0, sizeof(state));
	state.__bvr[1] = (uintptr_t)&target_function;
	state.__wvr[1] = (uintptr_t)&words[0];
	state.__wcr[1] = CR_STORE | CR_BAS(0xf);
	kr = set_debug_state(self_thread, &state);
	CHECK(kr == KERN_SUCCESS, "set a disabled state: %s", mach_error_string(kr));
	kr = get_debug_state(self_thread, &back);
	CHECK(kr == KERN_SUCCESS && state_is_zero(&back), "a state with nothing enabled does not read back as zeros");

	// an enabled breakpoint reads back with the registers masked: address bits 1:0 clear, privilege mode EL0 for every
	// register, the security state, higher mode and other fields not kept. Enabled but never run: it does not trigger
	memset(&state, 0, sizeof(state));
	state.__bvr[5] = (uintptr_t)&target_function | 3;
	state.__bcr[5] = CR_ENABLE | CR_BAS(0xf) | CR_SSC | CR_HMC;
	kr = set_debug_state(self_thread, &state);
	CHECK(kr == KERN_SUCCESS, "set a breakpoint: %s (%d)", mach_error_string(kr), kr);
	if (kr != KERN_SUCCESS) {
		printf("FAIL exception delivery of hardware breakpoints and watchpoints\n");
		return 1;
	}
	kr = get_debug_state(self_thread, &back);
	CHECK(kr == KERN_SUCCESS, "get: %s", mach_error_string(kr));
	CHECK(back.__bvr[5] == (uintptr_t)&target_function, "bvr[5] reads back %#llx, expected %p", (unsigned long long)back.__bvr[5], (void*)&target_function);
	CHECK(back.__bcr[5] == (CR_ENABLE | CR_BAS(0xf) | CR_PMC_EL0), "bcr[5] reads back %#llx, expected %#llx", (unsigned long long)back.__bcr[5], (unsigned long long)(CR_ENABLE | CR_BAS(0xf) | CR_PMC_EL0));
	CHECK(back.__bcr[0] == CR_PMC_EL0 && back.__wcr[15] == CR_PMC_EL0, "unused registers read back bcr[0] %#llx wcr[15] %#llx, expected %#llx", (unsigned long long)back.__bcr[0], (unsigned long long)back.__wcr[15], (unsigned long long)CR_PMC_EL0);
	memset(&state, 0, sizeof(state));
	arm_or_fail(&state, "disarm");
	kr = get_debug_state(self_thread, &back);
	CHECK(kr == KERN_SUCCESS && state_is_zero(&back), "disarming did not give a zero state back");

	// the debugger
	kr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
	CHECK(kr == KERN_SUCCESS, "mach_port_allocate: %s", mach_error_string(kr));
	kr = mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);
	CHECK(kr == KERN_SUCCESS, "mach_port_insert_right: %s", mach_error_string(kr));
	kr = thread_set_exception_ports(self_thread, EXC_MASK_BREAKPOINT, port, EXCEPTION_DEFAULT | MACH_EXCEPTION_CODES, THREAD_STATE_NONE);
	CHECK(kr == KERN_SUCCESS, "thread_set_exception_ports: %s", mach_error_string(kr));
	pthread_t h;
	pthread_create(&h, NULL, handler, NULL);

	// 1. a breakpoint on a function of this program: calling it triggers EXC_BREAKPOINT with the breakpoint's pc
	memset(&state, 0, sizeof(state));
	state.__bvr[0] = (uintptr_t)&target_function;
	state.__bcr[0] = CR_ENABLE | CR_PMC_EL0 | CR_BAS(0xf);
	arm_or_fail(&state, "breakpoint");
	int r = target_function(41);
	CHECK(r == 42, "target_function returned %d after the exception, expected 42", r);
	check_exception(0, 1 /* EXC_ARM_BREAKPOINT */, (int64_t)(uintptr_t)&target_function, "breakpoint");
	CHECK(exceptions() == 1, "breakpoint: %d exceptions, expected 1", exceptions());
	// the debugger disarmed it: running the function again does not trigger
	r = target_function(1);
	CHECK(r == 2 && exceptions() == 1, "disarmed breakpoint: result %d, %d exceptions, expected 2 and 1", r, exceptions());
	kr = get_debug_state(self_thread, &back);
	CHECK(kr == KERN_SUCCESS && state_is_zero(&back), "the debugger's disarm did not stick");

	// 2. a write watchpoint on the second word of an 8 byte aligned pair (bytes 4..7): a store to the first word does not
	// trigger it, a read of the second one does not either, a store to the second one does
	memset(&state, 0, sizeof(state));
	state.__wvr[3] = (uintptr_t)&words[0];
	state.__wcr[3] = CR_ENABLE | CR_PMC_EL0 | CR_STORE | CR_BAS(0xf0);
	arm_or_fail(&state, "write watchpoint");
	words[0] = 1;
	uint32_t v = words[1];
	CHECK(exceptions() == 1 && v == 0, "unwatched accesses: %d exceptions, read %u, expected 1 and 0", exceptions(), v);
	words[1] = 2;
	check_exception(1, 0x102 /* EXC_ARM_DA_DEBUG */, (int64_t)(uintptr_t)&words[1], "write watchpoint");
	CHECK(exceptions() == 2, "write watchpoint: %d exceptions, expected 2", exceptions());
	CHECK(words[1] == 2, "the watched store did not complete: %u", words[1]);

	// 3. a load watchpoint on the first word: a store does not trigger it, a load does
	memset(&state, 0, sizeof(state));
	state.__wvr[7] = (uintptr_t)&words[0];
	state.__wcr[7] = CR_ENABLE | CR_PMC_EL0 | CR_LOAD | CR_BAS(0x0f);
	arm_or_fail(&state, "read watchpoint");
	words[0] = 3;
	CHECK(exceptions() == 2, "a store triggered a load watchpoint (%d exceptions)", exceptions());
	v = words[0];
	check_exception(2, 0x102 /* EXC_ARM_DA_DEBUG */, (int64_t)(uintptr_t)&words[0], "read watchpoint");
	CHECK(exceptions() == 3 && v == 3, "read watchpoint: %d exceptions, read %u, expected 3 and 3", exceptions(), v);

	// 4. a breakpoint in the last register next to a watchpoint in the first: only the breakpoint is run, it triggers
	memset(&state, 0, sizeof(state));
	state.__bvr[15] = (uintptr_t)&target_function;
	state.__bcr[15] = CR_ENABLE | CR_PMC_EL0 | CR_BAS(0xf);
	state.__wvr[0] = (uintptr_t)&words[0];
	state.__wcr[0] = CR_ENABLE | CR_PMC_EL0 | CR_STORE | CR_BAS(0x0f);
	arm_or_fail(&state, "breakpoint and watchpoint");
	r = target_function(9);
	CHECK(r == 10, "target_function returned %d, expected 10", r);
	check_exception(3, 1 /* EXC_ARM_BREAKPOINT */, (int64_t)(uintptr_t)&target_function, "breakpoint next to a watchpoint");
	CHECK(exceptions() == 4, "breakpoint next to a watchpoint: %d exceptions, expected 4", exceptions());

	pthread_join(h, NULL);
	kr = get_debug_state(self_thread, &back);
	CHECK(kr == KERN_SUCCESS && state_is_zero(&back), "state not zero at the end");

	printf("%s exception delivery of hardware breakpoints and watchpoints\n", failures ? "FAIL" : "PASS");
	return failures != 0;
}

#else

int main(void) {
	printf("note: ARM_DEBUG_STATE64 is arm64 only\n");
	printf("PASS exception delivery of hardware breakpoints and watchpoints\n");
	return 0;
}

#endif
