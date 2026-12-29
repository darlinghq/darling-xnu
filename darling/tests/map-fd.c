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

/* map_fd(): the Mach call that maps a file, declared in <libc.h>. */

#include <errno.h>
#include <fcntl.h>
#include <libc.h>
#include <mach/mach.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;

#define CHECK(cond, what) do { if (!(cond)) { printf("FAIL: %s\n", what); failures++; } } while (0)

int main(void)
{
	char path[] = "/tmp/map-fd.XXXXXX";
	char data[3 * 16384];
	size_t page = vm_page_size, length = 2 * page + 100;
	int fd = mkstemp(path);

	if (fd < 0)
	{
		perror("mkstemp");
		return 1;
	}
	for (size_t i = 0; i < length; i++)
		data[i] = 'a' + i / page;
	CHECK(write(fd, data, length) == (ssize_t) length, "write");

	/* the whole file, at an address the kernel picks */
	vm_offset_t va = 0;
	kern_return_t kr = map_fd(fd, 0, &va, TRUE, length);
	CHECK(kr == KERN_SUCCESS && va != 0 && (va & vm_page_mask) == 0, "map anywhere");
	CHECK(kr == KERN_SUCCESS && memcmp((void*) va, data, length) == 0, "contents");

	/* the memory is writable and the writes stay private */
	if (kr == KERN_SUCCESS)
	{
		char c = 0;
		*(char*) va = 'Z';
		CHECK(pread(fd, &c, 1, 0) == 1 && c == 'a', "a write does not reach the file");
		CHECK(vm_deallocate(mach_task_self(), va, length) == KERN_SUCCESS, "vm_deallocate");
	}

	/* from a page boundary inside the file */
	va = 0;
	kr = map_fd(fd, page, &va, TRUE, page);
	CHECK(kr == KERN_SUCCESS && memcmp((void*) va, data + page, page) == 0, "map at an offset");
	if (kr == KERN_SUCCESS)
		vm_deallocate(mach_task_self(), va, page);

	/* into memory the caller has allocated */
	vm_address_t buffer = 0;
	CHECK(vm_allocate(mach_task_self(), &buffer, 3 * page, VM_FLAGS_ANYWHERE) == KERN_SUCCESS, "vm_allocate");
	memset((void*) buffer, 'q', 3 * page);
	va = buffer + page;
	kr = map_fd(fd, 0, &va, FALSE, page);
	CHECK(kr == KERN_SUCCESS && va == buffer + page, "map over allocated memory");
	CHECK(memcmp((void*) (buffer + page), data, page) == 0, "contents at the given address");
	CHECK(*(char*) buffer == 'q' && *(char*) (buffer + 2 * page) == 'q', "the neighbouring pages are untouched");

	va = buffer + 1;
	CHECK(map_fd(fd, 0, &va, FALSE, page) == KERN_INVALID_ADDRESS, "an address inside a page");
	vm_deallocate(mach_task_self(), buffer, 3 * page);
	va = buffer;
	CHECK(map_fd(fd, 0, &va, FALSE, page) == KERN_INVALID_ADDRESS, "an address with no memory");

	/* errors and the empty mapping */
	va = 0;
	CHECK(map_fd(fd, 1, &va, TRUE, page) == KERN_INVALID_ARGUMENT, "an offset inside a page");
	CHECK(map_fd(fd, 0, &va, TRUE, 0) == KERN_SUCCESS && va == 0, "length zero");
	CHECK(map_fd(-1, 0, &va, TRUE, page) == EBADF, "no descriptor");
	int wfd = open(path, O_WRONLY);
	CHECK(map_fd(wfd, 0, &va, TRUE, page) == KERN_PROTECTION_FAILURE, "a descriptor without read access");
	close(wfd);
	int pipes[2];
	CHECK(pipe(pipes) == 0, "pipe");
	CHECK(map_fd(pipes[0], 0, &va, TRUE, page) == KERN_INVALID_ARGUMENT, "a pipe");

	close(fd);
	unlink(path);
	if (failures == 0)
		printf("PASS: map_fd\n");
	return failures != 0;
}
