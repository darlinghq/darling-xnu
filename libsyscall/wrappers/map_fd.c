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

#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <mach/mach.h>

/*
 * map_fd() is the Mach call that old programs use to map a file, declared in
 * <libc.h>. It was a Mach trap of its own; here it is built on mmap(). The
 * results follow map_fd in the XNU sources (bsd/kern/kern_mman.c, xnu-1699):
 * the mapping is a private copy that can be read and written, the offset must
 * be a multiple of the page size, a length of zero succeeds and maps nothing,
 * and with find_space false the file replaces what is mapped at *va, which
 * must be a page boundary inside allocated memory. The caller frees the memory
 * with vm_deallocate().
 */
kern_return_t map_fd(int fd, vm_offset_t offset, vm_offset_t* va, boolean_t find_space, vm_size_t size)
{
	struct stat st;
	int flags;
	void* map;

	if (fstat(fd, &st) != 0)
		return errno; /* XNU passes on the descriptor lookup's EBADF */
	if (!S_ISREG(st.st_mode))
		return KERN_INVALID_ARGUMENT;
	flags = fcntl(fd, F_GETFL);
	if (flags == -1 || (flags & O_ACCMODE) == O_WRONLY)
		return KERN_PROTECTION_FAILURE;
	if (offset & vm_page_mask)
		return KERN_INVALID_ARGUMENT;
	if (size == 0)
		return KERN_SUCCESS;

	map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_FILE | MAP_PRIVATE, fd, offset);
	if (map == MAP_FAILED)
		return errno == ENOMEM ? KERN_NO_SPACE : KERN_FAILURE;

	if (find_space)
	{
		*va = (vm_offset_t) map;
		return KERN_SUCCESS;
	}

	kern_return_t kr = KERN_INVALID_ADDRESS;
	if ((*va & vm_page_mask) == 0)
		kr = vm_copy(mach_task_self(), (vm_address_t) map, (size + vm_page_mask) & ~vm_page_mask, *va);
	munmap(map, size);
	return kr;
}
