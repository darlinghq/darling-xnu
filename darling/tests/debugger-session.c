// A debugger's view of another process: spawn it suspended, task_for_pid(), exception ports on its task, thread state of its
// threads, ptrace(PT_ATTACHEXC), resume. This is the sequence debugserver (and so an IDE's Run with the debugger attached) uses,
// without any debugger code; every step uses public APIs and the public Mach exception protocol (mach/exc.defs, id 2405).
//
//   1. spawn suspended: posix_spawn(POSIX_SPAWN_START_SUSPENDED), task_for_pid(), task_set_exception_ports(EXC_MASK_BREAKPOINT),
//      kill(SIGCONT). The child executes a breakpoint instruction with a value in the first argument register. The debugger
//      gets EXC_BREAKPOINT, reads the thread state of the child's thread (pc inside the function that trapped), changes the
//      argument register (and steps over the instruction on arm64), replies KERN_SUCCESS; the child sees the new value.
//   2. bad access: the child stores to address 0. The debugger gets EXC_BAD_ACCESS (KERN_INVALID_ADDRESS, address 0) and
//      replies KERN_FAILURE: the child is killed by SIGSEGV, as without a debugger.
//   3. attach, in debugserver's order: task_for_pid(), exception port for EXC_MASK_SOFTWARE on the child's task, then
//      ptrace(PT_ATTACHEXC) to a running child blocked in read(). The SIGSTOP the attach sends arrives as EXC_SOFTWARE with
//      code EXC_SOFT_SIGNAL and the signal number; waitpid() reports the child stopped, once; task_threads() and thread_get_state()
//      work, the debugger replies and PT_CONTINUE resumes it and it exits normally.
//
// Needs the right to get a child's task port: on macOS root, or a caller authorised by taskgated (for example a developer
// user with Developer Tools access enabled, or a binary signed with com.apple.security.cs.debugger and a child with
// get-task-allow). Without it every scenario fails at task_for_pid with KERN_FAILURE and says so.
// Passes on arm64 and x86_64; other architectures print a SKIP line.
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_error.h>
#include <mach/exception.h>
#include <mach-o/dyld.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <unistd.h>

#if (defined(__arm64__) && !defined(__arm64e__)) || defined(__x86_64__)

#if defined(__arm64__)
typedef arm_thread_state64_t gp_state_t;
#define GP_FLAVOR ARM_THREAD_STATE64
#define GP_COUNT ARM_THREAD_STATE64_COUNT
#define STATE_PC(s) ((s).__pc)
#define STATE_SP(s) ((s).__sp)
#define STATE_ARG0(s) ((s).__x[0])
#define EXPECTED_BREAKPOINT_CODE 1 /* EXC_ARM_BREAKPOINT */
// the pc of a BRK is the instruction itself: the debugger steps over it
#define STEP_OVER(s) ((s).__pc += 4)
#else
typedef x86_thread_state64_t gp_state_t;
#define GP_FLAVOR x86_THREAD_STATE64
#define GP_COUNT x86_THREAD_STATE64_COUNT
#define STATE_PC(s) ((s).__rip)
#define STATE_SP(s) ((s).__rsp)
#define STATE_ARG0(s) ((s).__rax)
#define EXPECTED_BREAKPOINT_CODE 2 /* EXC_I386_BPT */
// the pc after an INT3 is already the next instruction
#define STEP_OVER(s) ((void)0)
#endif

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

#ifndef EXC_SOFT_SIGNAL
#define EXC_SOFT_SIGNAL 0x10003
#endif
#define MACH_EXCEPTION_RAISE_ID 2405 /* mach_exception_raise: EXCEPTION_DEFAULT | MACH_EXCEPTION_CODES */
#define TIMEOUT_MS 15000
#define CHILD_PIPE_FD 20 /* child to debugger */
#define PARENT_PIPE_FD 21 /* debugger to child */

static int failures;
static volatile pid_t live_child; // killed by the timeout handler
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); failures++; } } while (0)

// ---- the debuggee ----

__attribute__((noinline, used)) static long trap_function(long value) {
#if defined(__arm64__)
	register long x0 __asm__("x0") = value;
	__asm__ volatile("brk #0xf000" : "+r"(x0) : : "memory");
	return x0;
#else
	register long rax __asm__("rax") = value;
	__asm__ volatile("int3" : "+r"(rax) : : "memory");
	return rax;
#endif
}

static int child_trap(void) {
	uintptr_t fn = (uintptr_t)&trap_function;
	if (write(CHILD_PIPE_FD, &fn, sizeof fn) != sizeof fn)
		return 10;
	long r = trap_function(5);
	return r == 99 ? 3 : 4;
}

static int child_fault(void) {
	char c = 'x';
	if (write(CHILD_PIPE_FD, &c, 1) != 1)
		return 10;
	*(volatile int*)0 = 1;
	return 5;
}

static int child_wait(void) {
	char c;
	if (write(CHILD_PIPE_FD, "r", 1) != 1)
		return 10;
	// blocked in read() while the debugger attaches
	return read(PARENT_PIPE_FD, &c, 1) == 1 ? 0 : 6;
}

// ---- the debugger ----

typedef struct {
	pid_t pid;
	int from_child; // read end of the child's pipe
	int to_child;   // write end of the pipe the child reads
} child_t;

static int high_fd(int fd) {
	int n = fcntl(fd, F_DUPFD, 30);
	close(fd);
	return n;
}

static int spawn_child(const char* self, const char* role, int suspended, child_t* c) {
	int up[2], down[2];
	if (pipe(up) || pipe(down))
		return errno;
	c->from_child = high_fd(up[0]);
	int child_write = high_fd(up[1]);
	int child_read = high_fd(down[0]);
	c->to_child = high_fd(down[1]);

	posix_spawn_file_actions_t fa;
	posix_spawnattr_t attr;
	posix_spawn_file_actions_init(&fa);
	posix_spawnattr_init(&attr);
	posix_spawn_file_actions_adddup2(&fa, child_write, CHILD_PIPE_FD);
	posix_spawn_file_actions_adddup2(&fa, child_read, PARENT_PIPE_FD);
	posix_spawn_file_actions_addclose(&fa, c->from_child);
	posix_spawn_file_actions_addclose(&fa, c->to_child);
	posix_spawn_file_actions_addclose(&fa, child_write);
	posix_spawn_file_actions_addclose(&fa, child_read);
	if (suspended)
		posix_spawnattr_setflags(&attr, POSIX_SPAWN_START_SUSPENDED);
	char* argv[] = { (char*)self, "--debuggee", (char*)role, NULL };
	extern char** environ;
	int rc = posix_spawn(&c->pid, self, &fa, &attr, argv, environ);
	if (rc == 0)
		live_child = c->pid;
	posix_spawn_file_actions_destroy(&fa);
	posix_spawnattr_destroy(&attr);
	close(child_write);
	close(child_read);
	return rc;
}

static int wait_readable(int fd, int ms) {
	struct pollfd p = { fd, POLLIN, 0 };
	return poll(&p, 1, ms) == 1 && (p.revents & POLLIN);
}

static int wait_exit(pid_t pid, int* status, int ms) {
	for (int waited = 0; waited < ms; waited += 20) {
		pid_t r = waitpid(pid, status, WNOHANG);
		if (r == pid)
			return 1;
		usleep(20000);
	}
	return 0;
}

static void kill_child(child_t* c) {
	int status;
	if (c->pid > 0) {
		kill(c->pid, SIGKILL);
		while (waitpid(c->pid, &status, 0) < 0 && errno == EINTR)
			;
	}
	live_child = 0;
	close(c->from_child);
	close(c->to_child);
}

static mach_port_t new_exception_port(void) {
	mach_port_t port = MACH_PORT_NULL;
	kern_return_t kr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
	CHECK(kr == KERN_SUCCESS, "mach_port_allocate: %s", mach_error_string(kr));
	kr = mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);
	CHECK(kr == KERN_SUCCESS, "mach_port_insert_right: %s", mach_error_string(kr));
	return port;
}

static kern_return_t receive_exception(mach_port_t port, request_t* req) {
	memset(req, 0, sizeof *req);
	return mach_msg(&req->head, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof *req, port, TIMEOUT_MS, MACH_PORT_NULL);
}

static void reply_exception(const request_t* req, kern_return_t ret) {
	reply_t rep;
	memset(&rep, 0, sizeof rep);
	rep.head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(req->head.msgh_bits), 0);
	rep.head.msgh_size = sizeof rep;
	rep.head.msgh_remote_port = req->head.msgh_remote_port;
	rep.head.msgh_id = req->head.msgh_id + 100;
	rep.ndr = NDR_record;
	rep.ret = ret;
	kern_return_t kr = mach_msg(&rep.head, MACH_SEND_MSG, sizeof rep, 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
	CHECK(kr == KERN_SUCCESS, "mach_msg reply: %s", mach_error_string(kr));
}

static mach_port_t child_task(pid_t pid, const char* what) {
	mach_port_t task = MACH_PORT_NULL;
	kern_return_t kr = task_for_pid(mach_task_self(), pid, &task);
	CHECK(kr == KERN_SUCCESS, "%s: task_for_pid of our own child (needs root or taskgated authorisation): %s (%d)", what, mach_error_string(kr), kr);
	return kr == KERN_SUCCESS ? task : MACH_PORT_NULL;
}

static void scenario_trap(const char* self) {
	child_t c = { 0 };
	int rc = spawn_child(self, "trap", 1, &c);
	CHECK(rc == 0, "trap: posix_spawn suspended: %s", strerror(rc));
	if (rc)
		return;
	mach_port_t task = child_task(c.pid, "trap");
	mach_port_t port = new_exception_port();
	if (task != MACH_PORT_NULL) {
		kern_return_t kr = task_set_exception_ports(task, EXC_MASK_BREAKPOINT, port, EXCEPTION_DEFAULT | MACH_EXCEPTION_CODES, THREAD_STATE_NONE);
		CHECK(kr == KERN_SUCCESS, "trap: task_set_exception_ports on the child: %s (%d)", mach_error_string(kr), kr);
	}
	CHECK(!wait_readable(c.from_child, 1000), "trap: the suspended child ran before SIGCONT");
	CHECK(kill(c.pid, SIGCONT) == 0, "trap: SIGCONT: %s", strerror(errno));

	uintptr_t fn = 0;
	CHECK(wait_readable(c.from_child, TIMEOUT_MS) && read(c.from_child, &fn, sizeof fn) == sizeof fn, "trap: the child did not report its function address");

	request_t req;
	kern_return_t kr = receive_exception(port, &req);
	CHECK(kr == KERN_SUCCESS, "trap: no exception from the child: %s (%d)", mach_error_string(kr), kr);
	if (kr == KERN_SUCCESS) {
		CHECK(req.head.msgh_id == MACH_EXCEPTION_RAISE_ID, "trap: message id %d, expected %d", req.head.msgh_id, MACH_EXCEPTION_RAISE_ID);
		CHECK(req.exception == EXC_BREAKPOINT, "trap: exception %d, expected EXC_BREAKPOINT (%d)", req.exception, EXC_BREAKPOINT);
		CHECK(req.code_count >= 1 && req.code[0] == EXPECTED_BREAKPOINT_CODE, "trap: code[0] %lld (count %u), expected %d", (long long)req.code[0], req.code_count, EXPECTED_BREAKPOINT_CODE);

		gp_state_t state;
		mach_msg_type_number_t count = GP_COUNT;
		memset(&state, 0, sizeof state);
		kr = thread_get_state(req.thread.name, GP_FLAVOR, (thread_state_t)&state, &count);
		CHECK(kr == KERN_SUCCESS, "trap: thread_get_state of the child's thread: %s (%d)", mach_error_string(kr), kr);
		if (kr == KERN_SUCCESS) {
			uintptr_t pc = (uintptr_t)STATE_PC(state);
			// the pc is in (or right after, on x86_64) the function that trapped: a few instructions long
			CHECK(fn && pc >= fn && pc < fn + 64, "trap: pc %#lx is not inside the child's trap function at %#lx", (unsigned long)pc, (unsigned long)fn);
			CHECK(STATE_SP(state) != 0, "trap: sp is 0");
			CHECK(STATE_ARG0(state) == 5, "trap: argument register %lld, expected 5", (long long)STATE_ARG0(state));
			STATE_ARG0(state) = 99;
			STEP_OVER(state);
			kr = thread_set_state(req.thread.name, GP_FLAVOR, (thread_state_t)&state, GP_COUNT);
			CHECK(kr == KERN_SUCCESS, "trap: thread_set_state of the child's thread: %s (%d)", mach_error_string(kr), kr);
		}
		reply_exception(&req, KERN_SUCCESS);
	}

	int status = 0;
	int exited = wait_exit(c.pid, &status, TIMEOUT_MS);
	CHECK(exited, "trap: the child did not exit after the reply");
	CHECK(!exited || (WIFEXITED(status) && WEXITSTATUS(status) == 3), "trap: child status %#x, expected exit 3 (it must see the register the debugger wrote)", status);
	kill_child(&c);
}

static void scenario_fault(const char* self) {
	child_t c = { 0 };
	int rc = spawn_child(self, "fault", 1, &c);
	CHECK(rc == 0, "fault: posix_spawn suspended: %s", strerror(rc));
	if (rc)
		return;
	mach_port_t task = child_task(c.pid, "fault");
	mach_port_t port = new_exception_port();
	if (task != MACH_PORT_NULL) {
		kern_return_t kr = task_set_exception_ports(task, EXC_MASK_BAD_ACCESS, port, EXCEPTION_DEFAULT | MACH_EXCEPTION_CODES, THREAD_STATE_NONE);
		CHECK(kr == KERN_SUCCESS, "fault: task_set_exception_ports on the child: %s (%d)", mach_error_string(kr), kr);
	}
	kill(c.pid, SIGCONT);

	request_t req;
	kern_return_t kr = receive_exception(port, &req);
	CHECK(kr == KERN_SUCCESS, "fault: no exception from the child: %s (%d)", mach_error_string(kr), kr);
	if (kr == KERN_SUCCESS) {
		CHECK(req.exception == EXC_BAD_ACCESS, "fault: exception %d, expected EXC_BAD_ACCESS (%d)", req.exception, EXC_BAD_ACCESS);
		CHECK(req.code_count == 2 && req.code[0] == KERN_INVALID_ADDRESS && req.code[1] == 0, "fault: codes %lld, %lld (count %u), expected KERN_INVALID_ADDRESS and 0",
			(long long)req.code[0], (long long)req.code[1], req.code_count);
		reply_exception(&req, KERN_FAILURE);
	}

	int status = 0;
	int exited = wait_exit(c.pid, &status, TIMEOUT_MS);
	CHECK(exited, "fault: the child did not die after KERN_FAILURE");
	CHECK(!exited || (WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV), "fault: child status %#x, expected death by SIGSEGV", status);
	kill_child(&c);
}

static void scenario_attach(const char* self) {
	child_t c = { 0 };
	int rc = spawn_child(self, "wait", 0, &c);
	CHECK(rc == 0, "attach: posix_spawn: %s", strerror(rc));
	if (rc)
		return;
	char ready = 0;
	CHECK(wait_readable(c.from_child, TIMEOUT_MS) && read(c.from_child, &ready, 1) == 1, "attach: the child is not ready");
	usleep(200000); // let it block in read()

	// debugserver's order: the task port and the EXC_SOFTWARE port first, then the attach
	mach_port_t task = child_task(c.pid, "attach");
	mach_port_t port = new_exception_port();
	if (task != MACH_PORT_NULL) {
		kern_return_t kr = task_set_exception_ports(task, EXC_MASK_SOFTWARE, port, EXCEPTION_DEFAULT | MACH_EXCEPTION_CODES, THREAD_STATE_NONE);
		CHECK(kr == KERN_SUCCESS, "attach: task_set_exception_ports on the child: %s (%d)", mach_error_string(kr), kr);
	}

	int r = ptrace(PT_ATTACHEXC, c.pid, 0, 0);
	CHECK(r == 0, "attach: PT_ATTACHEXC: %s", strerror(errno));
	if (r == 0) {
		request_t req;
		kern_return_t kr = receive_exception(port, &req);
		CHECK(kr == KERN_SUCCESS, "attach: no EXC_SOFTWARE exception for the attach SIGSTOP: %s (%d)", mach_error_string(kr), kr);
		if (kr == KERN_SUCCESS) {
			CHECK(req.exception == EXC_SOFTWARE, "attach: exception %d, expected EXC_SOFTWARE (%d)", req.exception, EXC_SOFTWARE);
			CHECK(req.code_count == 2 && req.code[0] == EXC_SOFT_SIGNAL && req.code[1] == SIGSTOP, "attach: codes %#llx, %lld (count %u), expected EXC_SOFT_SIGNAL and SIGSTOP",
				(long long)req.code[0], (long long)req.code[1], req.code_count);
		}

		int status = 0;
		// XNU holds the child stopped while the debugger handles the signal exception, and wait4() reports that stop once:
		// bsd/kern/kern_sig.c (P_LSIGEXC, SSTOP, P_LWAITED cleared) and bsd/kern/kern_exit.c (W_STOPCODE under WUNTRACED, or
		// whenever the child is traced). debugserver does not rely on it (darlinghq/darling#2253 lists the wait4 gap).
		pid_t w = -1;
		for (int i = 0; i < TIMEOUT_MS / 20 && w != c.pid; ++i) {
			w = waitpid(c.pid, &status, WUNTRACED | WNOHANG);
			if (w != c.pid)
				usleep(20000);
		}
		CHECK(w == c.pid && WIFSTOPPED(status) && WSTOPSIG(status) == SIGSTOP, "attach: waitpid did not report the attached child stopped by SIGSTOP (%d, status %#x)", (int)w, status);
		w = waitpid(c.pid, &status, WUNTRACED | WNOHANG);
		CHECK(w == 0, "attach: waitpid reported the same stop twice (%d, status %#x)", (int)w, status);

		if (task != MACH_PORT_NULL) {
			thread_act_array_t threads = NULL;
			mach_msg_type_number_t n = 0;
			kr = task_threads(task, &threads, &n);
			CHECK(kr == KERN_SUCCESS && n >= 1, "attach: task_threads of the child: %s (%d), %u threads", mach_error_string(kr), kr, n);
			if (kr == KERN_SUCCESS && n >= 1) {
				gp_state_t state;
				mach_msg_type_number_t count = GP_COUNT;
				memset(&state, 0, sizeof state);
				kr = thread_get_state(threads[0], GP_FLAVOR, (thread_state_t)&state, &count);
				CHECK(kr == KERN_SUCCESS, "attach: thread_get_state of the stopped child: %s (%d)", mach_error_string(kr), kr);
				CHECK(kr != KERN_SUCCESS || (STATE_PC(state) != 0 && STATE_SP(state) != 0), "attach: pc or sp of the stopped child is 0");
			}
		}
		// the debugger handled the signal exception: the child's SIGSTOP is consumed, then it is continued with no signal
		reply_exception(&req, KERN_SUCCESS);

		r = ptrace(PT_CONTINUE, c.pid, (caddr_t)1, 0);
		CHECK(r == 0, "attach: PT_CONTINUE: %s", strerror(errno));
		CHECK(write(c.to_child, "g", 1) == 1, "attach: write to the child");
		int exited = wait_exit(c.pid, &status, TIMEOUT_MS);
		CHECK(exited, "attach: the child did not exit after PT_CONTINUE");
		CHECK(!exited || (WIFEXITED(status) && WEXITSTATUS(status) == 0), "attach: child status %#x, expected exit 0", status);
	}
	kill_child(&c);
}

static void timed_out(int sig) {
	static const char msg[] = "FAIL: timed out\nFAIL debugger session\n";
	if (live_child > 0)
		kill(live_child, SIGKILL);
	(void)!write(1, msg, sizeof msg - 1);
	_exit(1);
}

int main(int argc, char** argv) {
	if (argc == 3 && !strcmp(argv[1], "--debuggee")) {
		alarm(40);
		if (!strcmp(argv[2], "trap"))
			return child_trap();
		if (!strcmp(argv[2], "fault"))
			return child_fault();
		if (!strcmp(argv[2], "wait"))
			return child_wait();
		return 2;
	}

	signal(SIGALRM, timed_out);
	alarm(150);
	setvbuf(stdout, NULL, _IOLBF, 0);
	char self[PATH_MAX];
	uint32_t size = sizeof self;
	if (_NSGetExecutablePath(self, &size)) {
		printf("FAIL: cannot get the path of this program\nFAIL debugger session\n");
		return 1;
	}
	scenario_trap(self);
	scenario_fault(self);
	scenario_attach(self);
	printf("%s debugger session\n", failures ? "FAIL" : "PASS");
	return failures != 0;
}

#else

int main(void) {
	printf("SKIP debugger session: written for arm64 and x86_64\n");
	return 0;
}

#endif
