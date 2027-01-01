// Single-step as debugserver does it for lldb's stepi, next and step: MDSCR_EL1.SS in ARM_DEBUG_STATE64 on arm64, the trap
// flag (TF) in rflags on x86_64.
//
// A debugger (this process) holds a forked child's task port and its EXC_MASK_BREAKPOINT exception port. The child runs
// short assembly sequences that each start with a trap instruction (BRK, INT3). On the trap the debugger moves the pc past
// it (arm64), sets the registers the next instruction depends on, sets the step bit and replies. The thread must run
// exactly one instruction and stop with EXC_BREAKPOINT, codes {1, 0} (EXC_ARM_BREAKPOINT, EXC_I386_SGL), at the address
// that instruction leads to; on arm64 SS then reads back clear (XNU osfmk/arm64/sleh.c handle_sw_step_debug(),
// osfmk/arm64/status.c; osfmk/i386/trap.c for T_DEBUG). arm64 steps: a plain instruction, CBZ and B.EQ taken and not taken,
// a CBNZ to itself not taken and taken (the pc stays), a blocking read() syscall instruction during which the debugger
// maps memory into the child (Darling then calls into the stepped thread), and a spinning thread stopped with
// thread_suspend(), stepped and let go with thread_resume(). x86_64: one plain instruction after INT3.
//
// Needs the right to get a child's task port (root on macOS).
#include <errno.h>
#include <mach/mach.h>
#include <mach/mach_error.h>
#include <mach/mach_vm.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#if (defined(__arm64__) && !defined(__arm64e__)) || defined(__x86_64__)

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

#if defined(__arm64__)
typedef arm_thread_state64_t gp_state_t;
#define GP_FLAVOR ARM_THREAD_STATE64
#define GP_COUNT ARM_THREAD_STATE64_COUNT
#define PC(s) ((s).__pc)
#define TRAP_CODE 1 /* EXC_ARM_BREAKPOINT */
#define TRAP_LENGTH 4 /* the pc of a BRK is the BRK: the debugger steps over it */
#define MDSCR_SS 1ull
#define CPSR_Z (1u << 30)
#else
typedef x86_thread_state64_t gp_state_t;
#define GP_FLAVOR x86_THREAD_STATE64
#define GP_COUNT x86_THREAD_STATE64_COUNT
#define PC(s) ((s).__rip)
#define TRAP_CODE 2 /* EXC_I386_BPT */
#define TRAP_LENGTH 0 /* the pc after an INT3 is the next instruction */
#define RFLAGS_TF 0x100ull
#endif
#define STEP_CODE 1 /* EXC_ARM_BREAKPOINT, EXC_I386_SGL */
#define TIMEOUT_MS 10000
// no exception may follow the last step for this long
#define QUIET_MS 2000

static int failures;
static pid_t child;
static thread_act_t child_thread;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); failures++; } } while (0)

// The stepped code. Offsets from each function, arm64: s_plain BRK +0, step stops at +8; s_cbz BRK +0, CBZ +4,
// fall-through +8, target +12; s_beq likewise; s_self BRK +0, CBNZ to itself +4, next +8; s_read MOV +0, BRK +4, SVC +8,
// next +12; s_spin NOP +0, NOP +4, CBZ x0 back to +0 at +8, RET +12. x86_64: s_plain INT3 +0, NOP +1, step stops at +2.
void s_plain(void);
#if defined(__arm64__)
void s_cbz(void);
void s_beq(void);
void s_self(void);
long s_read(long fd, void* buf, long size);
void s_spin(long x0);
__asm__(".text\n.p2align 2\n"
	".private_extern _s_plain\n_s_plain:\n brk #0xf000\n nop\n nop\n ret\n"
	".private_extern _s_cbz\n_s_cbz:\n brk #0xf000\n cbz x0, 1f\n nop\n1: ret\n"
	".private_extern _s_beq\n_s_beq:\n brk #0xf000\n b.eq 1f\n nop\n1: ret\n"
	".private_extern _s_self\n_s_self:\n brk #0xf000\n1: cbnz x0, 1b\n ret\n"
	// read(fd, buf, size) as the Linux syscall instruction itself (x8 = 63), so that the step covers the blocking call
	".private_extern _s_read\n_s_read:\n mov x8, #63\n brk #0xf000\n svc #0\n ret\n"
	".private_extern _s_spin\n_s_spin:\n1: nop\n nop\n cbz x0, 1b\n ret\n");
#else
__asm__(".text\n.private_extern _s_plain\n_s_plain:\n int3\n nop\n nop\n ret\n");
#endif

typedef struct {
	const char* what;
	uintptr_t trap;  // the pc the trap reports
	uintptr_t stop;  // where the step stops
	int x0;          // arm64: x0 for the step, or -1
	int z;           // arm64: the Z flag for the step, or -1
	int s2c;         // call into the child while the step is armed
	int taken_self;  // the stop is the branch itself: clear x0 afterwards so that it falls through
} step_t;

static int data_pipe[2], start_pipe[2];

static void child_main(void) {
	char c, buf = 0;
	long n = 1;
	if (read(start_pipe[0], &c, 1) != 1)
		_exit(10);
	s_plain();
#if defined(__arm64__)
	s_cbz();
	s_cbz();
	s_beq();
	s_beq();
	s_self();
	s_self();
	n = s_read(data_pipe[0], &buf, 1);
	s_spin(0);
#else
	buf = 'x';
#endif
	_exit(n == 1 && buf == 'x' ? 0 : 11);
}

static void timed_out(int sig) {
	(void)sig;
	static const char msg[] = "FAIL: timed out\nFAIL thread single-step\n";
	write(1, msg, sizeof(msg) - 1);
	kill(child, SIGKILL);
	_exit(1);
}

static void give_up(const char* why) {
	printf("FAIL: %s\nFAIL thread single-step\n", why);
	kill(child, SIGKILL);
	exit(1);
}

static void reply(const request_t* req) {
	reply_t rep;
	memset(&rep, 0, sizeof rep);
	rep.head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(req->head.msgh_bits), 0);
	rep.head.msgh_size = sizeof rep;
	rep.head.msgh_remote_port = req->head.msgh_remote_port;
	rep.head.msgh_id = req->head.msgh_id + 100;
	rep.ndr = NDR_record;
	rep.ret = KERN_SUCCESS;
	kern_return_t kr = mach_msg(&rep.head, MACH_SEND_MSG, sizeof rep, 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
	CHECK(kr == KERN_SUCCESS, "mach_msg reply: %s", mach_error_string(kr));
}

static void get_state(thread_act_t thread, gp_state_t* state, const char* what) {
	mach_msg_type_number_t count = GP_COUNT;
	kern_return_t kr = thread_get_state(thread, GP_FLAVOR, (thread_state_t)state, &count);
	CHECK(kr == KERN_SUCCESS, "%s: thread_get_state: %s", what, mach_error_string(kr));
}

static void set_state(thread_act_t thread, gp_state_t* state, const char* what) {
	kern_return_t kr = thread_set_state(thread, GP_FLAVOR, (thread_state_t)state, GP_COUNT);
	CHECK(kr == KERN_SUCCESS, "%s: thread_set_state: %s", what, mach_error_string(kr));
}

// The next exception, at `pc`: a trap is EXC_BREAKPOINT {TRAP_CODE, 0 or its pc} (XNU gives the pc for a BRK, Darling 0),
// a completed step EXC_BREAKPOINT {1, 0} exactly.
static void receive(mach_port_t port, request_t* req, gp_state_t* state, uintptr_t pc, int trap, const char* what) {
	memset(req, 0, sizeof *req);
	kern_return_t kr = mach_msg(&req->head, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof *req, port, TIMEOUT_MS, MACH_PORT_NULL);
	if (kr != KERN_SUCCESS) {
		printf("FAIL: %s: no exception: %s (%d)\n", what, mach_error_string(kr), kr);
		give_up("the child stopped reporting");
	}
	int64_t code0 = trap ? TRAP_CODE : STEP_CODE;
	int code1_ok = req->code[1] == 0 || (trap && req->code[1] == (int64_t)pc);
	CHECK(req->exception == EXC_BREAKPOINT && req->code_count == 2 && req->code[0] == code0 && code1_ok,
		"%s: exception %d, %u codes %#llx %#llx, expected EXC_BREAKPOINT {%lld, 0}", what, req->exception, req->code_count,
		(long long)req->code[0], (long long)req->code[1], (long long)code0);
	child_thread = req->thread.name;
	get_state(child_thread, state, what);
	CHECK((uintptr_t)PC(*state) == pc, "%s: stopped at %#llx, expected %#lx", what, (unsigned long long)PC(*state), (unsigned long)pc);
}

// sets the step bit of the thread whose general registers are `state` (written back on x86_64)
static void set_step(thread_act_t thread, gp_state_t* state, const char* what) {
#if defined(__arm64__)
	arm_debug_state64_t ds;
	memset(&ds, 0, sizeof ds);
	ds.__mdscr_el1 = MDSCR_SS;
	kern_return_t kr = thread_set_state(thread, ARM_DEBUG_STATE64, (thread_state_t)&ds, ARM_DEBUG_STATE64_COUNT);
	(void)state;
#else
	state->__rflags |= RFLAGS_TF;
	kern_return_t kr = thread_set_state(thread, GP_FLAVOR, (thread_state_t)state, GP_COUNT);
#endif
	if (kr != KERN_SUCCESS) {
		printf("FAIL: %s: setting the step bit: %s (%d)\n", what, mach_error_string(kr), kr);
		give_up("single-step is not supported");
	}
}

// after a step: SS reads back clear (arm64); the debugger clears TF itself (x86_64)
static void check_step_done(thread_act_t thread, gp_state_t* state, const char* what) {
#if defined(__arm64__)
	arm_debug_state64_t ds;
	mach_msg_type_number_t count = ARM_DEBUG_STATE64_COUNT;
	kern_return_t kr = thread_get_state(thread, ARM_DEBUG_STATE64, (thread_state_t)&ds, &count);
	CHECK(kr == KERN_SUCCESS && !(ds.__mdscr_el1 & MDSCR_SS), "%s: SS still set after the step (kr %d, mdscr %#llx)", what,
		kr, (unsigned long long)ds.__mdscr_el1);
	(void)state;
#else
	state->__rflags &= ~RFLAGS_TF;
	set_state(thread, state, what);
#endif
}

static void run_step(mach_port_t port, task_t task, const step_t* s) {
	request_t req;
	gp_state_t state;
	receive(port, &req, &state, s->trap, 1, s->what);
	thread_act_t thread = req.thread.name;
	PC(state) = s->trap + TRAP_LENGTH;
#if defined(__arm64__)
	if (s->x0 >= 0)
		state.__x[0] = s->x0;
	if (s->z >= 0)
		state.__cpsr = s->z ? (state.__cpsr | CPSR_Z) : (state.__cpsr & ~CPSR_Z);
#endif
	set_state(thread, &state, s->what);
	set_step(thread, &state, s->what);
	reply(&req);

	mach_vm_address_t page = 0;
	if (s->s2c) {
		// the child is blocked in read() with the step armed: map memory into it, then let the read return
		usleep(300 * 1000);
		kern_return_t kr = mach_vm_allocate(task, &page, vm_page_size, VM_FLAGS_ANYWHERE);
		CHECK(kr == KERN_SUCCESS, "%s: mach_vm_allocate into the child: %s", s->what, mach_error_string(kr));
		CHECK(write(data_pipe[1], "x", 1) == 1, "%s: write: %s", s->what, strerror(errno));
	}

	receive(port, &req, &state, s->stop, 0, s->what);
	check_step_done(req.thread.name, &state, s->what);
#if defined(__arm64__)
	if (s->taken_self) {
		state.__x[0] = 0;
		set_state(req.thread.name, &state, s->what);
	}
#endif
	reply(&req);
	if (page)
		mach_vm_deallocate(task, page, vm_page_size);
}

#if defined(__arm64__)
// thread_suspend() of the spinning child, SS set, thread_resume(): one step from where it was stopped
static void suspended_step(mach_port_t port) {
	const char* what = "step after thread_suspend";
	const uintptr_t spin = (uintptr_t)&s_spin;
	gp_state_t state;
	uintptr_t pc = 0;
	for (int tries = 0; tries < 50; tries++) {
		usleep(20 * 1000);
		kern_return_t kr = thread_suspend(child_thread);
		CHECK(kr == KERN_SUCCESS, "%s: thread_suspend: %s", what, mach_error_string(kr));
		get_state(child_thread, &state, what);
		pc = PC(state);
		if (pc >= spin && pc < spin + 12)
			break;
		thread_resume(child_thread);
	}
	if (pc < spin || pc >= spin + 12)
		give_up("the child never spun in s_spin");
	set_step(child_thread, &state, what);
	kern_return_t kr = thread_resume(child_thread);
	CHECK(kr == KERN_SUCCESS, "%s: thread_resume: %s", what, mach_error_string(kr));

	// the CBZ at +8 is taken (x0 is 0): back to +0
	request_t req;
	receive(port, &req, &state, pc == spin + 8 ? spin : pc + 4, 0, what);
	check_step_done(req.thread.name, &state, what);
	state.__x[0] = 1;
	set_state(req.thread.name, &state, what);
	reply(&req);
}
#endif

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	signal(SIGALRM, timed_out);
	alarm(60);
	if (pipe(data_pipe) || pipe(start_pipe))
		give_up("pipe");
	child = fork();
	if (child == 0)
		child_main();
	if (child < 0)
		give_up("fork");

	task_t task = MACH_PORT_NULL;
	kern_return_t kr = task_for_pid(mach_task_self(), child, &task);
	if (kr != KERN_SUCCESS) {
		printf("FAIL: task_for_pid of the child (needs root): %s (%d)\n", mach_error_string(kr), kr);
		give_up("no task port");
	}
	mach_port_t port = MACH_PORT_NULL;
	kr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
	if (kr == KERN_SUCCESS)
		kr = mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);
	if (kr == KERN_SUCCESS)
		kr = task_set_exception_ports(task, EXC_MASK_BREAKPOINT, port, EXCEPTION_DEFAULT | MACH_EXCEPTION_CODES, THREAD_STATE_NONE);
	if (kr != KERN_SUCCESS)
		give_up("exception port on the child");
	if (write(start_pipe[1], "s", 1) != 1)
		give_up("start");

	const uintptr_t plain = (uintptr_t)&s_plain;
#if defined(__arm64__)
	const uintptr_t cbz = (uintptr_t)&s_cbz, beq = (uintptr_t)&s_beq;
	const uintptr_t self = (uintptr_t)&s_self, rd = (uintptr_t)&s_read;
	const step_t steps[] = {
		{ "plain instruction", plain, plain + 8, -1, -1, 0, 0 },
		{ "cbz taken", cbz, cbz + 12, 0, -1, 0, 0 },
		{ "cbz not taken", cbz, cbz + 8, 1, -1, 0, 0 },
		{ "b.eq taken", beq, beq + 12, -1, 1, 0, 0 },
		{ "b.eq not taken", beq, beq + 8, -1, 0, 0, 0 },
		{ "cbnz to itself, not taken", self, self + 8, 0, -1, 0, 0 },
		{ "cbnz to itself, taken", self, self + 4, 1, -1, 0, 1 },
		{ "read() with a call into the stepped thread", rd + 4, rd + 12, -1, -1, 1, 0 },
	};
#else
	const step_t steps[] = { { "plain instruction", plain + 1, plain + 2, -1, -1, 0, 0 } };
#endif
	for (size_t i = 0; i < sizeof steps / sizeof steps[0]; i++)
		run_step(port, task, &steps[i]);
#if defined(__arm64__)
	suspended_step(port);
#endif

	// nothing more: the child runs to its end
	request_t req;
	memset(&req, 0, sizeof req);
	kr = mach_msg(&req.head, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof req, port, QUIET_MS, MACH_PORT_NULL);
	CHECK(kr == MACH_RCV_TIMED_OUT, "an exception after the last step: %d (exception %d, codes %#llx %#llx)", kr,
		req.exception, (long long)req.code[0], (long long)req.code[1]);
	if (kr == KERN_SUCCESS)
		kill(child, SIGKILL);
	int status = 0;
	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0, "child status %#x", status);

	printf("%s thread single-step\n", failures ? "FAIL" : "PASS");
	return failures != 0;
}

#else

int main(void) {
	printf("note: single-step is tested on arm64 and x86_64 only\n");
	printf("PASS thread single-step\n");
	return 0;
}

#endif
