// mach_vm_map() of anonymous memory and mach_vm_allocate() (the system library's fast path): address
// masks and sizes, after XNU's vm_map_enter(), vm_map_enter_mem_object() and mach_vm_allocate_kernel().
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static kern_return_t map(mach_vm_address_t *a, mach_vm_size_t sz, mach_vm_offset_t mask, int flags)
{
	return mach_vm_map(mach_task_self(), a, sz, mask, flags, MACH_PORT_NULL, 0, FALSE,
			VM_PROT_READ | VM_PROT_WRITE, VM_PROT_ALL, VM_INHERIT_DEFAULT);
}

// bytes of the task's address space that are mapped
static mach_vm_size_t mapped_bytes(void)
{
	mach_vm_size_t total = 0;
	mach_vm_address_t a = 0;
	for (;;) {
		mach_vm_size_t sz = 0;
		vm_region_basic_info_data_64_t bi;
		mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
		mach_port_t obj;
		if (mach_vm_region(mach_task_self(), &a, &sz, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&bi, &cnt, &obj) != KERN_SUCCESS)
			return total;
		total += sz;
		a += sz;
	}
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	const mach_vm_size_t page = vm_page_size;
	const mach_vm_offset_t mask = 0xFFFFF;
	mach_vm_address_t a;
	kern_return_t kr;

	// A FIXED address that violates the mask is KERN_NO_SPACE, and what is mapped there and around it
	// stays, even with VM_FLAGS_OVERWRITE.
	{
		const mach_vm_size_t len = 4 * (mask + 1);
		mach_vm_address_t base = 0;
		CHECK(mach_vm_allocate(mach_task_self(), &base, len, VM_FLAGS_ANYWHERE) == KERN_SUCCESS, "setup");
		unsigned char *p = (unsigned char *)(uintptr_t)base;
		memset(p, 0x5a, len);
		const mach_vm_address_t want = ((base + mask) & ~mask) + page;
		a = want;
		kr = map(&a, page, mask, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE);
		CHECK(kr == KERN_NO_SPACE && a == want, "fixed, mask violated: kr=%d address %#llx, requested %#llx",
				kr, (unsigned long long)a, (unsigned long long)want);
		mach_vm_size_t changed = 0;
		for (mach_vm_size_t i = 0; i < len; i++)
			changed += p[i] != 0x5a;
		CHECK(changed == 0, "fixed, mask violated: %llu neighbouring bytes changed", (unsigned long long)changed);
		mach_vm_deallocate(mach_task_self(), base, len);
	}

	// A FIXED address inside a page means that page: the mask applies to it, and it is what is returned.
	{
		mach_vm_address_t base = 0;
		CHECK(map(&base, page, mask, VM_FLAGS_ANYWHERE) == KERN_SUCCESS, "setup");
		const int flags[] = { VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, VM_FLAGS_FIXED };
		for (int i = 0; i < 2; i++) {
			if (flags[i] == VM_FLAGS_FIXED)
				mach_vm_deallocate(mach_task_self(), base, page);
			a = base + 0x234;
			kr = map(&a, page, mask, flags[i]);
			CHECK(kr == KERN_SUCCESS && a == base, "fixed %#x inside a page: kr=%d address %#llx, want %#llx",
					flags[i], kr, (unsigned long long)a, (unsigned long long)base);
		}
		mach_vm_deallocate(mach_task_self(), base, page);
	}

	// A FIXED range that wraps around the address space.
	a = (mach_vm_address_t)0 - page;
	kr = map(&a, 2 * page, 0, VM_FLAGS_FIXED);
	CHECK(kr == KERN_INVALID_ADDRESS, "fixed range that wraps: kr=%d", kr);

	// mach_vm_allocate() with ANYWHERE does not take *addr as a hint, not even a free address.
	{
		const mach_vm_size_t len = 64 * page;
		mach_vm_address_t base = 0;
		CHECK(mach_vm_allocate(mach_task_self(), &base, len, VM_FLAGS_ANYWHERE) == KERN_SUCCESS, "setup");
		mach_vm_deallocate(mach_task_self(), base, len);
		const mach_vm_address_t free_address = base + len / 2;
		a = free_address;
		kr = mach_vm_allocate(mach_task_self(), &a, page, VM_FLAGS_ANYWHERE);
		CHECK(kr == KERN_SUCCESS && a != free_address, "allocate anywhere: kr=%d address %#llx", kr, (unsigned long long)a);
		if (kr == KERN_SUCCESS)
			mach_vm_deallocate(mach_task_self(), a, page);
	}

	// ANYWHERE honours any mask, and gives back the extra space of an unrounded size.
	{
		const mach_vm_offset_t masks[] = { 0xFFFFF, 0xFFFFF0, 0x3FFFFF, 0x100000 };
		const mach_vm_size_t before = mapped_bytes();
		for (int i = 0; i < 32; i++) {
			const mach_vm_offset_t m = masks[i % 4];
			a = 0;
			kr = map(&a, page + 1, m, VM_FLAGS_ANYWHERE);
			CHECK(kr == KERN_SUCCESS && (a & m) == 0, "mask %#llx: kr=%d address %#llx",
					(unsigned long long)m, kr, (unsigned long long)a);
			if (kr == KERN_SUCCESS) {
				memset((void *)(uintptr_t)a, 1, 2 * page);
				mach_vm_deallocate(mach_task_self(), a, 2 * page);
			}
		}
		const mach_vm_size_t after = mapped_bytes();
		CHECK(after == before, "%lld bytes left behind", (long long)(after - before));
	}

	// Sizes: mach_vm_map() refuses an empty one, mach_vm_allocate() does not.
	a = 0;
	kr = map(&a, 0, 0, VM_FLAGS_ANYWHERE);
	CHECK(kr == KERN_INVALID_ARGUMENT, "map of size 0: kr=%d", kr);
	a = 0x1234;
	kr = mach_vm_allocate(mach_task_self(), &a, 0, VM_FLAGS_ANYWHERE);
	CHECK(kr == KERN_SUCCESS && a == 0, "allocate of size 0: kr=%d address %#llx", kr, (unsigned long long)a);
	a = 0;
	kr = map(&a, (mach_vm_size_t)-1, 0, VM_FLAGS_ANYWHERE);
	CHECK(kr == KERN_INVALID_ARGUMENT, "map of size -1: kr=%d", kr);
	a = 0;
	kr = mach_vm_allocate(mach_task_self(), &a, (mach_vm_size_t)-1, VM_FLAGS_ANYWHERE);
	CHECK(kr == KERN_INVALID_ARGUMENT, "allocate of size -1: kr=%d", kr);

	// Sizes no address space can hold.
	{
		const mach_vm_size_t sizes[] = { (mach_vm_size_t)1 << 62, (mach_vm_size_t)0 - page };
		for (int i = 0; i < 2; i++) {
			a = 0;
			kr = map(&a, sizes[i], 0, VM_FLAGS_ANYWHERE);
			CHECK(kr == KERN_NO_SPACE, "size %#llx: kr=%d", (unsigned long long)sizes[i], kr);
		}
	}

	// Masks no address range can satisfy.
	{
		const mach_vm_offset_t masks[] = { (mach_vm_offset_t)-1, (mach_vm_offset_t)INT64_MAX };
		for (int i = 0; i < 2; i++) {
			a = (mach_vm_address_t)1 << 20;
			kr = map(&a, 2 * page, masks[i], VM_FLAGS_ANYWHERE);
			CHECK(kr == KERN_NO_SPACE, "mask %#llx: kr=%d", (unsigned long long)masks[i], kr);
		}
	}

	printf(failures ? "FAILED\n" : "PASS\n");
	return failures ? 1 : 0;
}
