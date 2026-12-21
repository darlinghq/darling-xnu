// Copyright (C) 2026 Lubos Dolezel
// SPDX-License-Identifier: GPL-3.0-or-later

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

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

static int partial_munmap(void) {
	const size_t page = (size_t)vm_page_size;
	volatile uint32_t* original = mmap(NULL, page * 3, PROT_READ | PROT_WRITE,
		MAP_SHARED | MAP_ANON, -1, 0);
	CHECK(original != MAP_FAILED, "partial-unmap mapping");
	original[(page * 2) / sizeof(*original)] = 0x13572468u;
	CHECK(munmap((char*)original + page, page) == 0, "partial munmap");

	memory_object_size_t entry_size = page;
	mach_port_t entry = MACH_PORT_NULL;
	kern_return_t kr = mach_make_memory_entry_64(mach_task_self(), &entry_size,
		(mach_vm_address_t)(uintptr_t)((char*)original + page * 2),
		VM_PROT_READ | VM_PROT_WRITE, &entry, MACH_PORT_NULL);
	CHECK(kr == KERN_SUCCESS, "entry after partial munmap: kr=%d", kr);
	volatile uint32_t* alias = NULL;
	CHECK(map_entry(entry, entry_size, &alias) == 0, "map partial-unmap remainder");
	CHECK(alias[0] == 0x13572468u, "partial-unmap entry offset: %#x", alias[0]);
	alias[0] = 0x24681357u;
	CHECK(original[(page * 2) / sizeof(*original)] == 0x24681357u,
		"partial-unmap remainder lost sharing");
	return 0;
}

static int fixed_replacement(void) {
	const size_t page = (size_t)vm_page_size;
	volatile uint32_t* original = mmap(NULL, page * 2, PROT_READ | PROT_WRITE,
		MAP_SHARED | MAP_ANON, -1, 0);
	CHECK(original != MAP_FAILED, "fixed-replacement mapping");
	original[page / sizeof(*original)] = 0x11112222u;

	memory_object_size_t old_size = page * 2;
	mach_port_t old_entry = MACH_PORT_NULL;
	kern_return_t kr = mach_make_memory_entry_64(mach_task_self(), &old_size,
		(mach_vm_address_t)(uintptr_t)original, VM_PROT_READ | VM_PROT_WRITE,
		&old_entry, MACH_PORT_NULL);
	CHECK(kr == KERN_SUCCESS, "old entry before MAP_FIXED: kr=%d", kr);
	volatile uint32_t* old_alias = NULL;
	CHECK(map_entry(old_entry, old_size, &old_alias) == 0, "map old fixed-replacement entry");

	void* replaced_address = (char*)original + page;
	void* replaced = mmap(replaced_address, page, PROT_READ | PROT_WRITE,
		MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
	CHECK(replaced == replaced_address, "MAP_FIXED replacement: %p", replaced);
	volatile uint32_t* replacement = replaced;
	replacement[0] = 0x33334444u;

	memory_object_size_t new_size = page;
	mach_port_t new_entry = MACH_PORT_NULL;
	kr = mach_make_memory_entry_64(mach_task_self(), &new_size,
		(mach_vm_address_t)(uintptr_t)replacement, VM_PROT_READ | VM_PROT_WRITE,
		&new_entry, MACH_PORT_NULL);
	CHECK(kr == KERN_SUCCESS, "new entry after MAP_FIXED: kr=%d", kr);
	volatile uint32_t* new_alias = NULL;
	CHECK(map_entry(new_entry, new_size, &new_alias) == 0, "map replacement entry");

	old_alias[page / sizeof(*old_alias)] = 0x55556666u;
	CHECK(replacement[0] == 0x33334444u, "MAP_FIXED replacement still aliases old object");
	new_alias[0] = 0x77778888u;
	CHECK(replacement[0] == 0x77778888u, "MAP_FIXED replacement entry is not live");
	return 0;
}

static int remote_mach_deallocate(void) {
	const size_t page = (size_t)vm_page_size;
	volatile uint32_t* original = mmap(NULL, page * 2, PROT_READ | PROT_WRITE,
		MAP_SHARED | MAP_ANON, -1, 0);
	CHECK(original != MAP_FAILED, "remote-deallocate mapping");
	original[0] = 0x01010101u;
	original[page / sizeof(*original)] = 0x02020202u;

	int parent_to_child[2], child_to_parent[2];
	CHECK(pipe(parent_to_child) == 0 && pipe(child_to_parent) == 0,
		"remote-deallocate pipes");
	pid_t child = fork();
	CHECK(child >= 0, "remote-deallocate fork");
	if (child == 0) {
		close(parent_to_child[1]);
		close(child_to_parent[0]);
		if (receive_byte(parent_to_child[0]) != 0)
			_exit(30);
		void* replacement = mmap((void*)original, page, PROT_READ | PROT_WRITE,
			MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
		if (replacement != (void*)original)
			_exit(31);
		original[0] = 0x30303030u;

		memory_object_size_t size = page;
		mach_port_t entry = MACH_PORT_NULL;
		kern_return_t kr = mach_make_memory_entry_64(mach_task_self(), &size,
			(mach_vm_address_t)(uintptr_t)original, VM_PROT_READ | VM_PROT_WRITE,
			&entry, MACH_PORT_NULL);
		volatile uint32_t* alias = NULL;
		if (kr != KERN_SUCCESS || map_entry(entry, size, &alias) != 0 ||
				send_byte(child_to_parent[1]) != 0 || receive_byte(parent_to_child[0]) != 0)
			_exit(32);
		if (original[0] != 0x30303030u)
			_exit(33);
		alias[0] = 0x34343434u;
		if (original[0] != 0x34343434u)
			_exit(34);

		size = page;
		entry = MACH_PORT_NULL;
		kr = mach_make_memory_entry_64(mach_task_self(), &size,
			(mach_vm_address_t)(uintptr_t)((char*)original + page),
			VM_PROT_READ | VM_PROT_WRITE, &entry, MACH_PORT_NULL);
		alias = NULL;
		if (kr != KERN_SUCCESS || map_entry(entry, size, &alias) != 0)
			_exit(35);
		alias[0] = 0x45454545u;
		if (send_byte(child_to_parent[1]) != 0)
			_exit(36);
		_exit(0);
	}

	close(parent_to_child[0]);
	close(child_to_parent[1]);
	mach_port_t child_task = MACH_PORT_NULL;
	kern_return_t kr = task_for_pid(mach_task_self(), child, &child_task);
	if (kr == KERN_SUCCESS)
		kr = mach_vm_deallocate(child_task, (mach_vm_address_t)(uintptr_t)original, page);
	CHECK(kr == KERN_SUCCESS, "remote mach_vm_deallocate: kr=%d", kr);
	CHECK(send_byte(parent_to_child[1]) == 0 && receive_byte(child_to_parent[0]) == 0,
		"remote-deallocate child replacement");
	original[0] = 0x41414141u;
	CHECK(send_byte(parent_to_child[1]) == 0 && receive_byte(child_to_parent[0]) == 0,
		"remote-deallocate child checks");
	int status = 0;
	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
		"remote-deallocate child status %#x", status);
	CHECK(original[page / sizeof(*original)] == 0x45454545u,
		"remote-deallocate remainder lost sharing");
	return 0;
}

static long host_shmem_kb(void) {
	const char* paths[] = { "/Volumes/SystemRoot/proc/meminfo", "/proc/meminfo" };
	for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); ++i) {
		FILE* file = fopen(paths[i], "r");
		if (!file)
			continue;
		char line[256];
		long value = -1;
		while (fgets(line, sizeof(line), file)) {
			if (sscanf(line, "Shmem: %ld kB", &value) == 1)
				break;
		}
		fclose(file);
		if (value >= 0)
			return value;
	}
	return -1;
}

static int repeated_unmap_releases_pages(void) {
	const size_t size = 32u * 1024u * 1024u;
	const long before = host_shmem_kb();
	CHECK(before >= 0, "read host shared-memory usage");
	for (unsigned iteration = 0; iteration < 12; ++iteration) {
		volatile uint8_t* mapping = mmap(NULL, size, PROT_READ | PROT_WRITE,
			MAP_SHARED | MAP_ANON, -1, 0);
		CHECK(mapping != MAP_FAILED, "repeated shared mapping %u", iteration);
		for (size_t at = 0; at < size; at += (size_t)vm_page_size)
			mapping[at] = (uint8_t)iteration;
		CHECK(munmap((void*)mapping, size) == 0, "repeated shared munmap %u", iteration);
	}
	usleep(100000);
	const long after = host_shmem_kb();
	CHECK(after >= 0 && after <= before + 128 * 1024,
		"unmapped memfd pages retained: before=%ldkB after=%ldkB", before, after);
	return 0;
}

static int exec_child(const char* address_text) {
	const size_t page = (size_t)vm_page_size;
	uintptr_t address = (uintptr_t)strtoull(address_text, NULL, 16);
	volatile uint32_t* mapping = mmap((void*)address, page, PROT_READ | PROT_WRITE,
		MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
	CHECK(mapping == (void*)address, "exec fixed mapping");
	mapping[0] = 0xabcdef01u;
	memory_object_size_t size = page;
	mach_port_t entry = MACH_PORT_NULL;
	kern_return_t kr = mach_make_memory_entry_64(mach_task_self(), &size, address,
		VM_PROT_READ | VM_PROT_WRITE, &entry, MACH_PORT_NULL);
	CHECK(kr == KERN_SUCCESS, "exec memory entry: kr=%d", kr);
	volatile uint32_t* alias = NULL;
	CHECK(map_entry(entry, size, &alias) == 0, "exec entry mapping");
	alias[0] = 0x10293847u;
	CHECK(mapping[0] == 0x10293847u, "exec retained a stale registration");
	return 0;
}

static int spawn_drops_registration(const char* executable) {
	const size_t page = (size_t)vm_page_size;
	void* mapping = mmap(NULL, page, PROT_READ | PROT_WRITE,
		MAP_SHARED | MAP_ANON, -1, 0);
	CHECK(mapping != MAP_FAILED, "spawn parent mapping");
	char address[2 + sizeof(uintptr_t) * 2 + 1];
	snprintf(address, sizeof(address), "%llx", (unsigned long long)(uintptr_t)mapping);
	char* const arguments[] = { (char*)executable, "--exec-check", address, NULL };
	pid_t child = -1;
	int error = posix_spawn(&child, executable, NULL, NULL, arguments, environ);
	CHECK(error == 0, "posix_spawn: %d", error);
	int status = 0;
	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
		"spawn/exec child status %#x", status);
	return 0;
}

int main(int argc, char** argv) {
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc == 3 && strcmp(argv[1], "--exec-check") == 0)
		return exec_child(argv[2]);
	if (short_shared_anonymous_mapping() != 0 ||
	    cross_task_shared_anonymous() != 0 || entry_created_after_fork() != 0 ||
	    private_allocation() != 0 || partial_munmap() != 0 || fixed_replacement() != 0 ||
	    remote_mach_deallocate() != 0 || repeated_unmap_releases_pages() != 0 ||
	    spawn_drops_registration(argv[0]) != 0)
		return 1;
	puts("PASS: anonymous and private memory entries remain live aliases across tasks");
	return 0;
}
