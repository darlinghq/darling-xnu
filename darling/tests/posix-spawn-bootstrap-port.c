// Copyright (C) 2026 Lubos Dolezel
// Checks the spawned task's bootstrap port and the parent's port independently.
#include <errno.h>
#include <mach/mach.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
extern int posix_spawnattr_setspecialport_np(posix_spawnattr_t *, mach_port_t, int);

enum { probe_message = 43101 };

static mach_port_t allocate_port(int make_send)
{
	mach_port_t port = MACH_PORT_NULL;
	kern_return_t kr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
	if (kr != KERN_SUCCESS)
		return MACH_PORT_NULL;
	if (make_send && mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS) {
		mach_port_destroy(mach_task_self(), port);
		return MACH_PORT_NULL;
	}
	return port;
}

static int child(void)
{
	mach_port_t port = MACH_PORT_NULL;
	if (task_get_bootstrap_port(mach_task_self(), &port) != KERN_SUCCESS || !MACH_PORT_VALID(port))
		return 2;

	mach_msg_header_t message = {
		.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0),
		.msgh_size = sizeof(message),
		.msgh_remote_port = port,
		.msgh_id = probe_message,
	};
	return mach_msg(&message, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof(message), 0,
		MACH_PORT_NULL, 2000, MACH_PORT_NULL) != KERN_SUCCESS;
}

static kern_return_t receive(mach_port_t port, mach_msg_timeout_t timeout)
{
	struct {
		mach_msg_header_t header;
		mach_msg_max_trailer_t trailer;
	} message;
	kern_return_t kr = mach_msg(&message.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0,
		sizeof(message), port, timeout, MACH_PORT_NULL);
	if (kr == KERN_SUCCESS && message.header.msgh_id != probe_message)
		return KERN_FAILURE;
	return kr;
}

static int run_spawn(const char *self, mach_port_t first, mach_port_t last, size_t count, pid_t *pid)
{
	posix_spawnattr_t attr;
	int error = posix_spawnattr_init(&attr);
	if (error != 0)
		return error;
	for (size_t i = 1; i < count && error == 0; ++i)
		error = posix_spawnattr_setspecialport_np(&attr, first, TASK_BOOTSTRAP_PORT);
	if (error == 0)
		error = posix_spawnattr_setspecialport_np(&attr, last, TASK_BOOTSTRAP_PORT);
	if (error == 0) {
		char *args[] = { (char *)self, "child", NULL };
		error = posix_spawn(pid, self, NULL, &attr, args, environ);
	}
	posix_spawnattr_destroy(&attr);
	return error;
}

static int child_exited(pid_t pid)
{
	int status = 0;
	return waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

int main(int argc, char **argv)
{
	if (argc > 1 && strcmp(argv[1], "child") == 0)
		return child();
	int check_page_limit = argc == 2 && strcmp(argv[1], "page-limit") == 0;
	if ((argc != 1 && !check_page_limit) || argv[0][0] != '/') {
		fprintf(stderr, "Invoke this test with its absolute path\n");
		return 2;
	}

	alarm(15);
	mach_port_t original = MACH_PORT_NULL;
	mach_port_t parent = allocate_port(1);
	mach_port_t alternate = MACH_PORT_NULL;
	mach_port_options_t options = { .flags = MPO_INSERT_SEND_RIGHT | MPO_IMMOVABLE_RECEIVE };
	mach_port_t receive_only = allocate_port(0);
	if (parent == MACH_PORT_NULL || receive_only == MACH_PORT_NULL ||
		mach_port_construct(mach_task_self(), &options, 0, &alternate) != KERN_SUCCESS ||
		task_get_bootstrap_port(mach_task_self(), &original) != KERN_SUCCESS ||
		task_set_bootstrap_port(mach_task_self(), parent) != KERN_SUCCESS) {
		fprintf(stderr, "Could not set up private bootstrap ports for the test\n");
		return 2;
	}

	// kern_exec.c accepts one page of actions, with an 8-byte header and 24-byte records.
	const size_t count = check_page_limit ? ((size_t)getpagesize() - 8) / 24 : 2;
	pid_t pid = -1;
	int error = run_spawn(argv[0], parent, alternate, count, &pid);
	kern_return_t alternate_result = receive(alternate, 2000);
	kern_return_t parent_result = receive(parent, 0);
	int child_ok = error == 0 && child_exited(pid);

	pid = -1;
	int invalid_first = run_spawn(argv[0], receive_only, alternate, 2, &pid);
	if (invalid_first == 0)
		child_exited(pid);
	pid = -1;
	int invalid_last = run_spawn(argv[0], alternate, receive_only, 2, &pid);
	if (invalid_last == 0)
		child_exited(pid);
	int too_many = EINVAL;
	if (check_page_limit) {
		pid = -1;
		too_many = run_spawn(argv[0], parent, alternate, count + 1, &pid);
		if (too_many == 0)
			child_exited(pid);
	}
	mach_port_t actual = MACH_PORT_NULL;
	int parent_kept = task_get_bootstrap_port(mach_task_self(), &actual) == KERN_SUCCESS && actual == parent;
	kern_return_t restore = task_set_bootstrap_port(mach_task_self(), original);
	printf("actions=%zu spawn=%d received=%d parent_receive=%d child_exited=%d invalid_first=%d invalid_last=%d parent_unchanged=%d\n",
		count, error, alternate_result, parent_result, child_ok, invalid_first, invalid_last, parent_kept);
	if (check_page_limit)
		printf("too_many_actions=%d\n", too_many);
	return error != 0 || alternate_result != KERN_SUCCESS || parent_result != MACH_RCV_TIMED_OUT ||
		!child_ok || invalid_first != EINVAL || invalid_last != EINVAL || too_many != EINVAL || !parent_kept || restore != KERN_SUCCESS;
}
