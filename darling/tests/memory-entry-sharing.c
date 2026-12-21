// Copyright (C) 2026 Lubos Dolezel
// SPDX-License-Identifier: GPL-3.0-or-later

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL: " __VA_ARGS__); fprintf(stderr, "\n"); return 1; } } while (0)

static int send_byte(int fd) {
	char byte = 1;
	return write(fd, &byte, 1) == 1 ? 0 : -1;
}

static int receive_byte(int fd) {
	char byte;
	return read(fd, &byte, 1) == 1 ? 0 : -1;
}

static int send_address(int fd, mach_vm_address_t address) {
	return write(fd, &address, sizeof(address)) == sizeof(address) ? 0 : -1;
}

static int receive_address(int fd, mach_vm_address_t* address) {
	return read(fd, address, sizeof(*address)) == sizeof(*address) ? 0 : -1;
}

static int short_shared_anonymous_mapping(void) {
	const size_t size = 257;
	volatile uint8_t* mapping = mmap(NULL, size, PROT_READ | PROT_WRITE,
		MAP_SHARED | MAP_ANON, -1, 0);
	CHECK(mapping != MAP_FAILED, "non-page-sized shared anonymous mmap");
	mapping[size - 1] = 0xa5;
	CHECK(mapping[size - 1] == 0xa5, "non-page-sized shared anonymous access");
	CHECK(munmap((void*)mapping, size) == 0, "non-page-sized shared anonymous munmap");
	return 0;
}

static int map_entry(mach_port_t entry, mach_vm_size_t size, volatile uint32_t** mapped) {
	mach_vm_address_t address = 0;
	kern_return_t kr = mach_vm_map(mach_task_self(), &address, size, 0,
		VM_FLAGS_ANYWHERE, entry, 0, FALSE,
		VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE,
		VM_INHERIT_DEFAULT);
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "FAIL: mach_vm_map returned %d\n", kr);
		return 1;
	}
	*mapped = (volatile uint32_t*)(uintptr_t)address;
	return 0;
}

static int cross_task_shared_anonymous(void) {
	const size_t size = (size_t)vm_page_size;
	volatile uint32_t* original = mmap(NULL, size, PROT_READ | PROT_WRITE,
		MAP_SHARED | MAP_ANON, -1, 0);
	CHECK(original != MAP_FAILED, "shared anonymous mmap");
	original[0] = 0x11223344u;

	memory_object_size_t entry_size = size;
	mach_port_t entry = MACH_PORT_NULL;
	kern_return_t kr = mach_make_memory_entry_64(mach_task_self(), &entry_size,
		(mach_vm_address_t)(uintptr_t)original, VM_PROT_READ | VM_PROT_WRITE,
		&entry, MACH_PORT_NULL);
	CHECK(kr == KERN_SUCCESS && entry_size == size,
		"shared anonymous memory entry: kr=%d size=%llu", kr,
		(unsigned long long)entry_size);

	int child_ready[2], parent_ready[2];
	CHECK(pipe(child_ready) == 0 && pipe(parent_ready) == 0, "pipes");
	pid_t child = fork();
	CHECK(child >= 0, "fork");
	if (child == 0) {
		close(child_ready[0]);
		close(parent_ready[1]);
		mach_vm_address_t alias_address = 0;
		if (send_byte(child_ready[1]) != 0 ||
		    receive_address(parent_ready[0], &alias_address) != 0 || alias_address == 0)
			_exit(10);
		volatile uint32_t* alias = (volatile uint32_t*)(uintptr_t)alias_address;
		if (alias[0] != 0x11223344u)
			_exit(11);
		alias[0] = 0xa1b2c3d4u;
		if (send_byte(child_ready[1]) != 0 || receive_byte(parent_ready[0]) != 0)
			_exit(12);
		if (alias[0] != 0x55667788u)
			_exit(13);
		original[0] = 0xdeadbeefu;
		if (send_byte(child_ready[1]) != 0)
			_exit(14);
		_exit(0);
	}

	close(child_ready[1]);
	close(parent_ready[0]);
	CHECK(receive_byte(child_ready[0]) == 0, "child map-ready notification");
	mach_port_t child_task = MACH_PORT_NULL;
	kr = task_for_pid(mach_task_self(), child, &child_task);
	mach_vm_address_t alias_address = 0;
	if (kr == KERN_SUCCESS) {
		kr = mach_vm_map(child_task, &alias_address, entry_size, 0, VM_FLAGS_ANYWHERE,
			entry, 0, FALSE, VM_PROT_READ | VM_PROT_WRITE,
			VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_DEFAULT);
	}
	if (kr != KERN_SUCCESS) {
		close(parent_ready[1]);
		int status = 0;
		waitpid(child, &status, 0);
		CHECK(0, "map entry into child task: kr=%d", kr);
	}
	CHECK(send_address(parent_ready[1], alias_address) == 0, "send child mapping address");
	CHECK(receive_byte(child_ready[0]) == 0, "child first write notification");
	uint32_t child_entry_write = original[0];
	original[0] = 0x55667788u;
	int parent_notification = send_byte(parent_ready[1]);
	int child_notification = receive_byte(child_ready[0]);
	uint32_t child_original_write = original[0];
	int status = 0;
	pid_t waited = waitpid(child, &status, 0);
	CHECK(child_entry_write == 0xa1b2c3d4u,
		"child memory-entry write was not visible in original mapping: %#x", child_entry_write);
	CHECK(parent_notification == 0 && child_notification == 0,
		"parent write was not visible through the child's memory-entry mapping");
	CHECK(child_original_write == 0xdeadbeefu,
		"child original-mapping write was not visible to parent: %#x", child_original_write);
	CHECK(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
		"child status %#x", status);
	return 0;
}

static int entry_created_after_fork(void) {
	const size_t size = (size_t)vm_page_size;
	volatile uint32_t* original = mmap(NULL, size, PROT_READ | PROT_WRITE,
		MAP_SHARED | MAP_ANON, -1, 0);
	CHECK(original != MAP_FAILED, "inherited shared anonymous mmap");
	original[0] = 0x01020304u;

	pid_t child = fork();
	CHECK(child >= 0, "second fork");
	if (child == 0) {
		memory_object_size_t entry_size = size;
		mach_port_t entry = MACH_PORT_NULL;
		kern_return_t kr = mach_make_memory_entry_64(mach_task_self(), &entry_size,
			(mach_vm_address_t)(uintptr_t)original, VM_PROT_READ | VM_PROT_WRITE,
			&entry, MACH_PORT_NULL);
		volatile uint32_t* alias = NULL;
		if (kr != KERN_SUCCESS || map_entry(entry, entry_size, &alias) != 0)
			_exit(20);
		alias[0] = 0x89abcdefu;
		_exit(0);
	}
	int status = 0;
	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
		"post-fork entry child status %#x", status);
	CHECK(original[0] == 0x89abcdefu,
		"entry made after fork did not retain the inherited shared object: %#x", original[0]);
	return 0;
}

static int private_allocation(void) {
	const mach_vm_size_t size = vm_page_size;
	mach_vm_address_t original = 0;
	kern_return_t kr = mach_vm_allocate(mach_task_self(), &original, size,
		VM_FLAGS_ANYWHERE);
	CHECK(kr == KERN_SUCCESS, "mach_vm_allocate: kr=%d", kr);
	*(volatile uint32_t*)(uintptr_t)original = 0x31415926u;

	memory_object_size_t entry_size = size;
	mach_port_t entry = MACH_PORT_NULL;
	kr = mach_make_memory_entry_64(mach_task_self(), &entry_size, original,
		VM_PROT_READ | VM_PROT_WRITE, &entry, MACH_PORT_NULL);
	CHECK(kr == KERN_SUCCESS, "private memory entry: kr=%d", kr);
	volatile uint32_t* alias = NULL;
	CHECK(map_entry(entry, entry_size, &alias) == 0, "map private memory entry");
	CHECK(alias[0] == 0x31415926u, "private entry initial contents: %#x", alias[0]);
	alias[0] = 0x27182818u;
	CHECK(*(volatile uint32_t*)(uintptr_t)original == 0x27182818u,
		"private entry alias-to-original write");
	*(volatile uint32_t*)(uintptr_t)original = 0x16180339u;
	CHECK(alias[0] == 0x16180339u, "private entry original-to-alias write");
	return 0;
}

int main(void) {
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (short_shared_anonymous_mapping() != 0 ||
	    cross_task_shared_anonymous() != 0 || entry_created_after_fork() != 0 ||
	    private_allocation() != 0)
		return 1;
	puts("PASS: anonymous and private memory entries remain live aliases across tasks");
	return 0;
}
