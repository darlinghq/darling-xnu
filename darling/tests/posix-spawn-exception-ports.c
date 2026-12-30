// CFLAGS:
// posix_spawnattr_setexceptionports_np() gives the new process the exception ports it names.
#include <mach/mach.h>
#include <pthread.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

enum { behavior = EXCEPTION_DEFAULT | MACH_EXCEPTION_CODES };

static mach_port_t ports[2];
static volatile int messages[2];
static int failures;

static void expect(int ok, const char *name)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
	failures += !ok;
}

// Counts the exceptions and lets each one kill the process.
static void *serve(void *index)
{
	const long i = (long)index;
	for (;;) {
		struct { mach_msg_header_t head; char room[1024]; } in = { 0 };
		struct { mach_msg_header_t head; NDR_record_t ndr; kern_return_t result; } out = { 0 };
		if (mach_msg(&in.head, MACH_RCV_MSG, 0, sizeof(in), ports[i], MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL) != 0)
			return NULL;
		messages[i]++;
		out.head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(in.head.msgh_bits), 0);
		out.head.msgh_size = sizeof(out);
		out.head.msgh_remote_port = in.head.msgh_remote_port;
		out.head.msgh_id = in.head.msgh_id + 100;
		out.ndr = NDR_record;
		out.result = KERN_FAILURE;
		mach_msg(&out.head, MACH_SEND_MSG, sizeof(out), 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
	}
}

static void set(posix_spawnattr_t *attr, exception_mask_t mask, mach_port_t port)
{
	if (posix_spawnattr_setexceptionports_np(attr, mask, port, behavior, THREAD_STATE_NONE) != 0)
		expect(0, "posix_spawnattr_setexceptionports_np");
}

// Returns the error of posix_spawn(). Otherwise expects the crash to reach the given ports; with first < 0 the spawn has
// to fail, and nothing else is checked.
static int crash(const char *self, const char *mode, posix_spawnattr_t *attr, int first, int second, const char *name)
{
	char *args[] = { (char *)self, (char *)mode, NULL };
	pid_t pid = -1;
	int status = 0;
	messages[0] = messages[1] = 0;
	const int error = posix_spawn(&pid, self, NULL, attr, args, environ);
	posix_spawnattr_destroy(attr);
	if (error != 0)
		return error;
	waitpid(pid, &status, 0);
	if (first >= 0)
		expect(WIFSIGNALED(status) && messages[0] == first && messages[1] == second, name);
	return 0;
}

static boolean_t has_send_rights(mach_port_t port)
{
	mach_port_status_t state = { 0 };
	mach_msg_type_number_t count = MACH_PORT_RECEIVE_STATUS_COUNT;
	mach_port_get_attributes(mach_task_self(), port, MACH_PORT_RECEIVE_STATUS, (mach_port_info_t)&state, &count);
	return state.mps_srights;
}

static mach_port_urefs_t references(mach_port_t port)
{
	mach_port_urefs_t count = 0;
	mach_port_get_refs(mach_task_self(), port, MACH_PORT_RIGHT_SEND, &count);
	return count;
}

int main(int argc, char **argv)
{
	posix_spawnattr_t attr;
	setvbuf(stdout, NULL, _IONBF, 0);
	if (argc > 1 && strcmp(argv[1], "crash") == 0)
		return *(volatile int *)16;
	for (long i = 0; i < 2; i++) {
		pthread_t thread;
		mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &ports[i]);
		mach_port_insert_right(mach_task_self(), ports[i], ports[i], MACH_MSG_TYPE_MAKE_SEND);
		pthread_create(&thread, NULL, serve, (void *)i);
	}
	if (argc > 1 && strcmp(argv[1], "replace") == 0) {
		// The first process gave this one a port for breakpoints. The new image gets it for its crash.
		exception_mask_t mask;
		mach_msg_type_number_t count = 1;
		exception_handler_t handler;
		exception_behavior_t old_behavior;
		thread_state_flavor_t flavor;
		if (task_get_exception_ports(mach_task_self(), EXC_MASK_BREAKPOINT, &mask, &count, &handler, &old_behavior, &flavor) != 0)
			return 3;
		char *args[] = { argv[0], "crash", NULL };
		posix_spawnattr_init(&attr);
		posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETEXEC);
		set(&attr, EXC_MASK_BAD_ACCESS, handler);
		posix_spawn(NULL, argv[0], NULL, &attr, args, environ);
		return 2;
	}

	alarm(120); // a lost reply must not hang the test
	posix_spawnattr_init(&attr);
	set(&attr, EXC_MASK_BAD_ACCESS, ports[0]);
	expect(crash(argv[0], "crash", &attr, 1, 0, "the crash reaches the port") == 0, "spawn with a port");

	posix_spawnattr_init(&attr);
	set(&attr, EXC_MASK_BAD_ACCESS | EXC_MASK_BREAKPOINT, ports[1]);
	set(&attr, EXC_MASK_BAD_ACCESS, ports[0]);
	expect(crash(argv[0], "crash", &attr, 1, 0, "the last port for a mask counts") == 0, "spawn with two ports");

	posix_spawnattr_init(&attr);
	set(&attr, EXC_MASK_BREAKPOINT, ports[0]);
	expect(crash(argv[0], "crash", &attr, 0, 0, "another exception does not reach it") == 0, "spawn with another mask");

	posix_spawnattr_init(&attr);
	set(&attr, EXC_MASK_BREAKPOINT, ports[0]);
	set(&attr, EXC_MASK_BAD_ACCESS, 0xdeadb0);
	expect(crash(argv[0], "crash", &attr, -1, 0, NULL) != 0, "a name that is no right is an error");

	task_set_exception_ports(mach_task_self(), EXC_MASK_BAD_ACCESS, ports[1], behavior, THREAD_STATE_NONE);
	posix_spawnattr_init(&attr);
	set(&attr, EXC_MASK_BAD_ACCESS, ports[0]);
	expect(crash(argv[0], "crash", &attr, 1, 0, "it replaces an inherited port") == 0, "spawn with an inherited port");
	posix_spawnattr_init(&attr);
	set(&attr, EXC_MASK_BAD_ACCESS, MACH_PORT_NULL);
	expect(crash(argv[0], "crash", &attr, 0, 0, "a null port clears an inherited one") == 0, "spawn with a null port");
	task_set_exception_ports(mach_task_self(), EXC_MASK_BAD_ACCESS, MACH_PORT_NULL, behavior, THREAD_STATE_NONE);

	posix_spawnattr_init(&attr);
	set(&attr, EXC_MASK_BREAKPOINT, ports[0]);
	expect(crash(argv[0], "replace", &attr, 1, 0, "POSIX_SPAWN_SETEXEC sets it for the new image") == 0, "spawn before POSIX_SPAWN_SETEXEC");

	posix_spawnattr_init(&attr);
	set(&attr, EXC_MASK_BREAKPOINT, ports[0]);
	posix_spawnattr_setexceptionports_np(&attr, EXC_MASK_BAD_ACCESS, ports[1], 99, THREAD_STATE_NONE);
	expect(crash(argv[0], "crash", &attr, -1, 0, NULL) != 0, "an unknown behavior is an error");

	// Once this process gives up its own right, none is left: the dead processes and the failed spawns kept nothing.
	for (int i = 0; i < 2; i++) {
		expect(references(ports[i]) == 1 && has_send_rights(ports[i]), "the caller keeps its right");
		mach_port_deallocate(mach_task_self(), ports[i]);
		for (int n = 0; n < 50 && has_send_rights(ports[i]); n++)
			usleep(100000);
		expect(!has_send_rights(ports[i]), "no right is left over");
	}
	return failures != 0;
}
