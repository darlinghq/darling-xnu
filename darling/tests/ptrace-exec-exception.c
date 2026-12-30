// A traced process that calls exec stops with SIGTRAP, and a tracer that asked for signals as Mach exceptions (PT_SIGEXC,
// PT_ATTACHEXC) gets that one, and all later ones, as EXC_SOFTWARE with EXC_SOFT_SIGNAL: the request belongs to the
// process, not to the image it runs (P_LSIGEXC in XNU's p_lflag, bsd/kern/kern_exec.c). Debuggers see an exec by it.
//
//   the target sends its task port to the tracer, its parent, which sets the exception port
//   it is then traced, by its own PT_TRACE_ME and PT_SIGEXC or by the parent's PT_ATTACHEXC, and executes this program
//   again, which raises SIGUSR1 and exits with 9
//   the tracer replies to every exception; it suppresses each signal with PT_THUPDATE
// Expected: (SIGSTOP for the attach,) SIGTRAP, SIGUSR1, each as an exception, and the exit status 9.
//
// macOS lets a program attach to a process only if that one is signed with com.apple.security.get-task-allow, as Xcode
// signs debug builds: there, sign this program ad hoc with that entitlement.
// Prints one PASS or FAIL line for each way to be traced; exits 0 if both passed. Passes on macOS and in Darling.
//
// Copyright (C) 2026 Lubos Dolezel
#include <errno.h>
#include <mach/mach.h>
#include <mach/mach_error.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
	mach_msg_header_t head;
	mach_msg_body_t body;
	mach_msg_port_descriptor_t task;
	mach_msg_trailer_t trailer;
} port_message_t;

// mach_exception_raise of mach_exc.defs, laid out as MIG does
#pragma pack(push, 4)
typedef struct {
	mach_msg_header_t head;
	mach_msg_body_t body;
	mach_msg_port_descriptor_t thread, task;
	NDR_record_t ndr;
	exception_type_t exception;
	mach_msg_type_number_t code_count;
	int64_t code[2];
	char room[256];
} exception_message_t;

typedef struct {
	mach_msg_header_t head;
	NDR_record_t ndr;
	kern_return_t result;
} reply_message_t;
#pragma pack(pop)

static void check(const char *what, kern_return_t kr)
{
	if (kr != KERN_SUCCESS) {
		printf("FAIL %s: %s\n", what, mach_error_string(kr));
		exit(2);
	}
}

static void target(const char *self, int go, int trace_me)
{
	mach_port_t parent;
	port_message_t m = { 0 };
	char byte;

	check("task_get_bootstrap_port", task_get_bootstrap_port(mach_task_self(), &parent));
	m.head.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
	m.head.msgh_size = offsetof(port_message_t, trailer);
	m.head.msgh_remote_port = parent;
	m.body.msgh_descriptor_count = 1;
	m.task.name = mach_task_self();
	m.task.disposition = MACH_MSG_TYPE_COPY_SEND;
	m.task.type = MACH_MSG_PORT_DESCRIPTOR;
	check("sending the task port", mach_msg(&m.head, MACH_SEND_MSG, m.head.msgh_size, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL));
	while (read(go, &byte, 1) < 0 && errno == EINTR)
		;
	if (trace_me && (ptrace(PT_TRACE_ME, 0, 0, 0) != 0 || ptrace(PT_SIGEXC, 0, 0, 0) != 0)) {
		perror("PT_TRACE_ME, PT_SIGEXC");
		_exit(3);
	}
	execl(self, self, "execed", (char *)NULL);
	perror("execl");
	_exit(4);
}

static int session(const char *self, int trace_me)
{
	mach_port_t port, exc_port, bootstrap;
	port_message_t m = { 0 };
	char seen[200] = "";
	int go[2], status = 0, ended = 0;

	check("mach_port_allocate", mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port));
	check("mach_port_insert_right", mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND));
	check("mach_port_allocate", mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &exc_port));
	check("mach_port_insert_right", mach_port_insert_right(mach_task_self(), exc_port, exc_port, MACH_MSG_TYPE_MAKE_SEND));
	check("task_get_bootstrap_port", task_get_bootstrap_port(mach_task_self(), &bootstrap));
	check("task_set_bootstrap_port", task_set_bootstrap_port(mach_task_self(), port));
	pipe(go);
	pid_t pid = fork();
	if (pid == 0)
		target(self, go[0], trace_me);
	check("task_set_bootstrap_port", task_set_bootstrap_port(mach_task_self(), bootstrap));
	kern_return_t kr = mach_msg(&m.head, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(m), port, 10000, MACH_PORT_NULL);
	// the new image looks up its services there while it starts
	if (kr == KERN_SUCCESS)
		kr = task_set_bootstrap_port(m.task.name, bootstrap);
	if (kr == KERN_SUCCESS)
		kr = task_set_exception_ports(m.task.name, EXC_MASK_SOFTWARE, exc_port, EXCEPTION_DEFAULT | MACH_EXCEPTION_CODES,
			THREAD_STATE_NONE);
	if (kr == KERN_SUCCESS && !trace_me && ptrace(PT_ATTACHEXC, pid, 0, 0) != 0) {
		perror("PT_ATTACHEXC");
		kr = KERN_FAILURE;
	}
	if (kr != KERN_SUCCESS)
		kill(pid, SIGKILL);
	check("preparing the target", kr);
	write(go[1], "g", 1);

	for (int waited = 0; waited < 100 && !ended;) {
		exception_message_t e;
		memset(&e, 0, sizeof(e));
		kr = mach_msg(&e.head, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(e), exc_port, 100, MACH_PORT_NULL);
		if (kr == MACH_RCV_TIMED_OUT) {
			waited++;
			// the stops themselves are reported here, too; the exceptions are what this test looks at
			ended = waitpid(pid, &status, WNOHANG) == pid && !WIFSTOPPED(status);
			continue;
		}
		check("receiving an exception", kr);
		size_t n = strlen(seen);
		if (e.exception == EXC_SOFTWARE && e.code[0] == EXC_SOFT_SIGNAL)
			snprintf(seen + n, sizeof(seen) - n, " signal %d", (int)e.code[1]);
		else
			snprintf(seen + n, sizeof(seen) - n, " exception %d code %#llx", e.exception, (long long)e.code[0]);
		if (ptrace(PT_THUPDATE, pid, (caddr_t)(uintptr_t)e.thread.name, 0) != 0)
			perror("PT_THUPDATE");
		reply_message_t r = { { 0 } };
		r.head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(e.head.msgh_bits), 0);
		r.head.msgh_size = sizeof(r);
		r.head.msgh_remote_port = e.head.msgh_remote_port;
		r.head.msgh_id = e.head.msgh_id + 100;
		r.ndr = NDR_record;
		r.result = KERN_SUCCESS;
		check("replying", mach_msg(&r.head, MACH_SEND_MSG, sizeof(r), 0, MACH_PORT_NULL, 0, MACH_PORT_NULL));
	}
	if (!ended)
		kill(pid, SIGKILL);

	char expected[100];
	if (trace_me)
		snprintf(expected, sizeof(expected), " signal %d signal %d", SIGTRAP, SIGUSR1);
	else
		snprintf(expected, sizeof(expected), " signal %d signal %d signal %d", SIGSTOP, SIGTRAP, SIGUSR1);
	int ok = ended && WIFEXITED(status) && WEXITSTATUS(status) == 9 && strcmp(seen, expected) == 0;
	printf("%s %s:%s; %s %#x\n", ok ? "PASS" : "FAIL", trace_me ? "PT_TRACE_ME and PT_SIGEXC" : "PT_ATTACHEXC", seen,
		ended ? "wait status" : "did not end,", status);
	return ok;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	if (argc > 1) {
		raise(SIGUSR1);
		return 9;
	}
	int ok = session(argv[0], 1);
	ok &= session(argv[0], 0);
	return !ok;
}
