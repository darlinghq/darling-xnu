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

// mach_vm_protect, mach_vm_write and mach_vm_read_overwrite on another task, as a debugger makes them, when that task
// dies: they fail with MACH_SEND_INVALID_DEST once it is dead (a zombie or reaped), as on macOS 26.7.3 and 10.14.4,
// and a call that is under way when the task dies returns (on macOS it never waits for the task; in Darling the task
// itself applies the change and a stopped task cannot, so the call waits until the task resumes or dies).
// The child's task port reaches the parent through the bootstrap port it inherits.

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); fflush(stdout); } } while (0)

static char area[8192] __attribute__((aligned(4096)));
#define PAGE ((mach_vm_address_t)(uintptr_t) area)

typedef struct { mach_msg_header_t h; mach_msg_body_t b; mach_msg_port_descriptor_t p; } port_msg_t;
typedef struct { port_msg_t m; mach_msg_trailer_t t; } port_rcv_t;

// forks a child that only waits, and returns its task port
static task_t spawn(pid_t* out_pid)
{
	mach_port_t rcv, saved;
	mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &rcv);
	mach_port_insert_right(mach_task_self(), rcv, rcv, MACH_MSG_TYPE_MAKE_SEND);
	task_get_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, &saved);
	task_set_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, rcv);
	pid_t pid = fork();
	if (pid == 0) {
		mach_port_t parent;
		task_get_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, &parent);
		port_msg_t m;
		memset(&m, 0, sizeof(m));
		m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
		m.h.msgh_size = sizeof(m);
		m.h.msgh_remote_port = parent;
		m.b.msgh_descriptor_count = 1;
		m.p.name = mach_task_self();
		m.p.disposition = MACH_MSG_TYPE_COPY_SEND;
		m.p.type = MACH_MSG_PORT_DESCRIPTOR;
		mach_msg(&m.h, MACH_SEND_MSG, sizeof(m), 0, MACH_PORT_NULL, 0, MACH_PORT_NULL);
		for (;;)
			pause();
	}
	task_set_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, saved);
	port_rcv_t r;
	memset(&r, 0, sizeof(r));
	kern_return_t kr = mach_msg(&r.m.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(r), rcv, 10000, MACH_PORT_NULL);
	mach_port_mod_refs(mach_task_self(), rcv, MACH_PORT_RIGHT_RECEIVE, -1);
	*out_pid = pid;
	return kr == KERN_SUCCESS ? r.m.p.name : MACH_PORT_NULL;
}

static void check_all(const char* when, task_t task, kern_return_t want)
{
	kern_return_t kr = mach_vm_protect(task, PAGE, 4096, FALSE, VM_PROT_READ | VM_PROT_WRITE);
	CHECK(kr == want, "%s: mach_vm_protect %#x, want %#x", when, kr, want);
	char byte = 1;
	kr = mach_vm_write(task, PAGE, (vm_offset_t) &byte, 1);
	CHECK(kr == want, "%s: mach_vm_write %#x, want %#x", when, kr, want);
	mach_vm_size_t got = 0;
	kr = mach_vm_read_overwrite(task, PAGE, 1, (mach_vm_address_t)(uintptr_t) &byte, &got);
	CHECK(kr == want, "%s: mach_vm_read_overwrite %#x, want %#x", when, kr, want);
}

static task_t pending_task;
static _Atomic int pending_done;
static kern_return_t pending_kr;

static void* protect_in_background(void* arg)
{
	(void) arg;
	pending_kr = mach_vm_protect(pending_task, PAGE, 4096, FALSE, VM_PROT_READ);
	atomic_store(&pending_done, 1);
	return NULL;
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);

	// a task that has died, before and after it is reaped
	pid_t pid;
	task_t task = spawn(&pid);
	CHECK(task != MACH_PORT_NULL, "no task port from the child");
	check_all("alive", task, KERN_SUCCESS);
	kill(pid, SIGKILL);
	usleep(300000);
	check_all("zombie", task, MACH_SEND_INVALID_DEST);
	waitpid(pid, NULL, 0);
	check_all("reaped", task, MACH_SEND_INVALID_DEST);
	mach_port_deallocate(mach_task_self(), task);

	// a call under way when the task dies: the task is stopped, so in Darling it cannot apply the change
	pending_task = spawn(&pid);
	CHECK(pending_task != MACH_PORT_NULL, "no task port from the second child");
	kill(pid, SIGSTOP);
	usleep(300000);
	pthread_t t;
	pthread_create(&t, NULL, protect_in_background, NULL);
	usleep(500000);
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);
	for (int i = 0; i < 100 && !atomic_load(&pending_done); i++)
		usleep(100000);
	CHECK(atomic_load(&pending_done), "mach_vm_protect still waits 10 s after the task died");
	if (atomic_load(&pending_done)) {
		pthread_join(t, NULL);
		CHECK(pending_kr == KERN_SUCCESS || pending_kr == MACH_SEND_INVALID_DEST,
			"mach_vm_protect under way when the task died: %#x, want KERN_SUCCESS or MACH_SEND_INVALID_DEST", pending_kr);
	}

	if (failures == 0)
		printf("PASS: VM calls on a task that dies\n");
	else
		printf("%d failure(s)\n", failures);
	fflush(stdout);
	_exit(failures != 0);
}
