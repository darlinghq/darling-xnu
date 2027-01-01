// Copyright (C) 2026 Lubos Dolezel
//
// mach_vm_map() of a memory entry: VM_FLAGS_TPRO, address masks and size limits.
//
// The expectations are observations of macOS 26.7.3 (x86_64): VM_FLAGS_TPRO (0x1000) is accepted when the
// maximum protection allows read and write and the current protection allows read, and fails with
// KERN_PROTECTION_FAILURE otherwise. An ANYWHERE mapping honours the mask (the address has none of the mask's
// bits set); a FIXED address that violates the mask is KERN_NO_SPACE; a mask of all ones or a size that cannot
// fit the map is KERN_NO_SPACE, and a size of (mach_vm_size_t)-1 is KERN_INVALID_ARGUMENT. Systems older than
// macOS 11 do not know the flag and reject it with KERN_INVALID_ARGUMENT; the flag checks are skipped there.
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>
#include <stdlib.h>

#ifndef VM_FLAGS_TPRO
#define VM_FLAGS_TPRO 0x1000
#endif

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

// The object of every mapping: a read-write memory entry of one 16 KiB region (the mapping then goes through
// the task's memory-map interface rather than through the anonymous-memory fast path of the system library).
static mach_port_t entry;

static kern_return_t map(mach_vm_address_t *a, mach_vm_size_t sz, mach_vm_offset_t mask, int flags, vm_prot_t cur, vm_prot_t max)
{
	return mach_vm_map(mach_task_self(), a, sz, mask, flags, entry, 0, FALSE, cur, max, VM_INHERIT_DEFAULT);
}

// number of regions of the task's address space
static int region_count(void)
{
	int n = 0;
	mach_vm_address_t a = 0;
	for (;;) {
		mach_vm_size_t sz = 0;
		vm_region_basic_info_data_64_t bi;
		mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
		mach_port_t obj;
		if (mach_vm_region(mach_task_self(), &a, &sz, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&bi, &cnt, &obj) != KERN_SUCCESS)
			break;
		n++;
		a += sz;
	}
	return n;
}

static void free_(mach_vm_address_t a, mach_vm_size_t sz) { mach_vm_deallocate(mach_task_self(), a, sz); }

static void tpro(const char *what, vm_prot_t cur, vm_prot_t max, kern_return_t want)
{
	mach_vm_address_t a = 0;
	kern_return_t kr = map(&a, 0x4000, 0, VM_FLAGS_ANYWHERE | VM_FLAGS_TPRO, cur, max);
	CHECK(kr == want, "TPRO %s: kr=%d, want %d", what, kr, want);
	if (kr == KERN_SUCCESS)
		free_(a, 0x4000);
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	struct utsname u;
	uname(&u);
	int have_tpro = atoi(u.release) >= 20;
	const mach_vm_size_t sz = 0x4000;
	const vm_prot_t rw = VM_PROT_READ | VM_PROT_WRITE;

	mach_vm_address_t src = 0;
	memory_object_size_t esz = sz;
	mach_vm_allocate(mach_task_self(), &src, sz, VM_FLAGS_ANYWHERE);
	kern_return_t ekr = mach_make_memory_entry_64(mach_task_self(), &esz, src, rw, &entry, MACH_PORT_NULL);
	if (ekr != KERN_SUCCESS || esz != sz) {
		printf("FAIL: memory entry: kr=%d size=%#llx\n", ekr, (unsigned long long)esz);
		return 1;
	}

	if (have_tpro) {
		tpro("cur rw, max rw", rw, rw, KERN_SUCCESS);
		tpro("cur r, max rw", VM_PROT_READ, rw, KERN_SUCCESS);
		tpro("cur r, max r", VM_PROT_READ, VM_PROT_READ, KERN_PROTECTION_FAILURE);
		tpro("cur none, max rw", VM_PROT_NONE, rw, KERN_PROTECTION_FAILURE);
		tpro("cur rw, max r", rw, VM_PROT_READ, KERN_PROTECTION_FAILURE);
	}

	// An ANYWHERE mapping honours the mask: none of the mask's bits are set in the address.
	mach_vm_offset_t masks[] = { 0xFFFFF, 0x3FFFFFFF, 0xFFFFF0, 0x1FFFF };
	for (unsigned i = 0; i < sizeof(masks) / sizeof(masks[0]); i++) {
		mach_vm_address_t a = 0;
		kern_return_t kr = map(&a, sz, masks[i], VM_FLAGS_ANYWHERE, rw, rw);
		CHECK(kr == KERN_SUCCESS, "anywhere mask %#llx: kr=%d", (unsigned long long)masks[i], kr);
		if (kr == KERN_SUCCESS) {
			CHECK((a & masks[i]) == 0, "anywhere mask %#llx: address %#llx violates it", (unsigned long long)masks[i], (unsigned long long)a);
			// the whole mapping is usable and nothing around it was lost
			memset((void *)(uintptr_t)a, 0x5a, sz);
			free_(a, sz);
		}
	}

	// A mapping that is released and mapped again at the same, mask-conforming address works with FIXED;
	// a FIXED address that violates the mask is KERN_NO_SPACE.
	{
		mach_vm_address_t a = 0, b;
		kern_return_t kr = map(&a, sz, 0xFFFFF, VM_FLAGS_ANYWHERE, rw, rw);
		CHECK(kr == KERN_SUCCESS, "setup mapping: kr=%d", kr);
		if (kr == KERN_SUCCESS) {
			free_(a, sz);
			b = a;
			kr = map(&b, sz, 0xFFFFF, VM_FLAGS_FIXED, rw, rw);
			CHECK(kr == KERN_SUCCESS && b == a, "fixed at a conforming address: kr=%d", kr);
			if (kr == KERN_SUCCESS)
				free_(b, sz);
			// one page further: a smaller offset is rounded away where pages are 16 KiB
			b = a + vm_page_size;
			kr = map(&b, sz, 0xFFFFF, VM_FLAGS_FIXED, rw, rw);
			CHECK(kr == KERN_NO_SPACE, "fixed at an address that violates the mask: kr=%d, want %d", kr, KERN_NO_SPACE);
			if (kr == KERN_SUCCESS)
				free_(b, sz);
		}
	}

	// Limits: a size beyond the memory entry's and a mask that cannot be satisfied fail without mapping anything.
	{
		mach_vm_size_t sizes[] = { (mach_vm_size_t)-1, (mach_vm_size_t)-0x1000, (mach_vm_size_t)1 << 63, (mach_vm_size_t)1 << 62 };
		kern_return_t want[] = { KERN_INVALID_ARGUMENT, KERN_INVALID_ARGUMENT, KERN_INVALID_ARGUMENT, KERN_INVALID_ARGUMENT };
		for (unsigned i = 0; i < 4; i++) {
			mach_vm_address_t a = 0;
			kern_return_t kr = map(&a, sizes[i], 0, VM_FLAGS_ANYWHERE, rw, rw);
			CHECK(kr == want[i], "size %#llx: kr=%d, want %d", (unsigned long long)sizes[i], kr, want[i]);
			if (kr == KERN_SUCCESS)
				free_(a, sizes[i]);
		}
		mach_vm_address_t a = 0;
		kern_return_t kr = map(&a, sz, (mach_vm_offset_t)-1, VM_FLAGS_ANYWHERE, rw, rw);
		CHECK(kr == KERN_NO_SPACE, "mask of all ones: kr=%d, want %d", kr, KERN_NO_SPACE);
		if (kr == KERN_SUCCESS)
			free_(a, sz);
	}

	// Mappings with a large alignment reserve extra space to find an aligned address; the extra space is given
	// back, whether the request succeeds or fails: neither leaves regions behind.
	{
		int before = region_count();
		for (int i = 0; i < 20; i++) {
			mach_vm_address_t a = 0;
			kern_return_t kr = map(&a, sz, 0x3FFFFFFF, VM_FLAGS_ANYWHERE, rw, rw);
			CHECK(kr == KERN_SUCCESS, "aligned mapping %d: kr=%d", i, kr);
			if (kr == KERN_SUCCESS)
				free_(a, sz);
			a = 0;
			kr = map(&a, sz, (mach_vm_offset_t)-1, VM_FLAGS_ANYWHERE, rw, rw);
			if (kr == KERN_SUCCESS)
				free_(a, sz);
			a = 0x1000;
			kr = map(&a, sz, 0xFFFFF, VM_FLAGS_FIXED, rw, rw);
			if (kr == KERN_SUCCESS)
				free_(a, sz);
		}
		int after = region_count();
		CHECK(after == before, "the address space has %d regions after the requests, %d before", after, before);
	}

	printf(failures ? "FAILED\n" : "PASS\n");
	return failures ? 1 : 0;
}
