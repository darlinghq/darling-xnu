// Copyright (C) 2026 Lubos Dolezel
//
// vm_protect() and mach_vm_protect() change whole pages: the start of the range need not be page aligned, and
// every page the range touches gets the new protection (mprotect() itself refuses an unaligned start with EINVAL).
// An empty range succeeds and changes nothing; in a 64-bit process a range that wraps around the address space is
// KERN_INVALID_ARGUMENT.
//
// Observed on macOS 26.7.3 (x86_64). Run it with no arguments, on macOS or in Darling (x86_64 and i386).
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

// The current protection of the page at addr
static vm_prot_t protection_at(void *addr)
{
	mach_vm_address_t a = (mach_vm_address_t) (uintptr_t) addr;
	mach_vm_size_t size = 0;
	vm_region_basic_info_data_64_t info;
	mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
	mach_port_t object = MACH_PORT_NULL;
	if (mach_vm_region(mach_task_self(), &a, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t) &info, &count, &object) != KERN_SUCCESS)
		return -1;
	if (a > (mach_vm_address_t) (uintptr_t) addr)
		return -1;
	return info.protection;
}

int main(void)
{
	const size_t page = vm_page_size;
	char *p = mmap(NULL, 4 * page, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	if (p == MAP_FAILED) {
		printf("FAIL mmap\n");
		return 1;
	}
	memset(p, 1, 4 * page);

	// A range inside the second page that starts at an offset: the whole page becomes read-only
	kern_return_t kr = vm_protect(mach_task_self(), (vm_address_t) (p + page + 0x10), 0x100, FALSE, VM_PROT_READ);
	CHECK(kr == KERN_SUCCESS, "vm_protect of an unaligned range: %d", kr);
	CHECK(protection_at(p + page) == VM_PROT_READ, "second page: protection %d", protection_at(p + page));
	CHECK(protection_at(p) == (VM_PROT_READ | VM_PROT_WRITE), "first page: protection %d", protection_at(p));
	CHECK(protection_at(p + 2 * page) == (VM_PROT_READ | VM_PROT_WRITE), "third page: protection %d", protection_at(p + 2 * page));

	// A short range across the end of the third page touches the third and the fourth
	kr = mach_vm_protect(mach_task_self(), (mach_vm_address_t) (uintptr_t) (p + 3 * page - 0x10), 0x20, FALSE, VM_PROT_READ);
	CHECK(kr == KERN_SUCCESS, "mach_vm_protect across a page boundary: %d", kr);
	CHECK(protection_at(p + 2 * page) == VM_PROT_READ && protection_at(p + 3 * page) == VM_PROT_READ,
		"third and fourth pages: protection %d %d", protection_at(p + 2 * page), protection_at(p + 3 * page));

	// Making it writable again from an unaligned start
	kr = vm_protect(mach_task_self(), (vm_address_t) (p + 1), 4 * page - 1, FALSE, VM_PROT_READ | VM_PROT_WRITE);
	CHECK(kr == KERN_SUCCESS, "vm_protect back to read-write: %d", kr);
	for (int i = 0; i < 4; i++)
		CHECK(protection_at(p + i * page) == (VM_PROT_READ | VM_PROT_WRITE), "page %d: protection %d", i, protection_at(p + i * page));
	p[page] = 2;

	// An empty range changes nothing, even unaligned
	kr = vm_protect(mach_task_self(), (vm_address_t) (p + 0x10), 0, FALSE, VM_PROT_NONE);
	CHECK(kr == KERN_SUCCESS && protection_at(p) == (VM_PROT_READ | VM_PROT_WRITE), "empty range: %d, protection %d", kr, protection_at(p));

#ifdef __LP64__
	// A range that wraps around. (Only checked in a 64-bit process: in a 32-bit one Darling hands the range to
	// mprotect(), which changes the mapped part below the first hole before it fails, while XNU checks the whole
	// range first.)
	kr = mach_vm_protect(mach_task_self(), (mach_vm_address_t) (uintptr_t) (p + page), (mach_vm_size_t) -page, FALSE, VM_PROT_READ);
	CHECK(kr == KERN_INVALID_ARGUMENT, "wrapping range: %d", kr);
#endif

	munmap(p, 4 * page);
	if (failures) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
