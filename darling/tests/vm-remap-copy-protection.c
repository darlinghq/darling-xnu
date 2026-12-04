// Copyright (C) 2026 Lubos Dolezel
//
// mach_vm_remap() with copy = TRUE of a range with a single protection: the copy has the source's current
// protection and the full maximum protection (observed on macOS 26.7.3 and 10.14.4). The caller learns both
// through cur_protection and max_protection, and the copy's contents are those of the source.
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	const mach_vm_size_t sz = 0x4000;
	int prots[3] = { PROT_READ, PROT_READ | PROT_EXEC, PROT_READ | PROT_WRITE };
	for (int i = 0; i < 3; i++) {
		mach_vm_address_t src = 0, dst = 0;
		mach_vm_allocate(mach_task_self(), &src, sz, VM_FLAGS_ANYWHERE);
		memset((void *)(uintptr_t)src, 0xc3, sz);
		mprotect((void *)(uintptr_t)src, sz, prots[i]);

		vm_prot_t cur = 0, max = 0;
		kern_return_t kr = mach_vm_remap(mach_task_self(), &dst, sz, 0, VM_FLAGS_ANYWHERE, mach_task_self(), src, TRUE, &cur, &max, VM_INHERIT_DEFAULT);
		CHECK(kr == KERN_SUCCESS, "remap of a protection-%d range: kr=%d", prots[i], kr);
		if (kr != KERN_SUCCESS)
			continue;
		CHECK(cur == prots[i], "protection-%d source: cur_protection %d", prots[i], cur);
		CHECK(max == VM_PROT_ALL, "protection-%d source: max_protection %d, want %d", prots[i], max, VM_PROT_ALL);

		mach_vm_size_t rsz = 0;
		vm_region_basic_info_data_64_t bi;
		mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
		mach_port_t obj;
		mach_vm_address_t ra = dst;
		kr = mach_vm_region(mach_task_self(), &ra, &rsz, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&bi, &cnt, &obj);
		CHECK(kr == KERN_SUCCESS && ra == dst && bi.protection == prots[i], "protection-%d source: the copy's region has protection %d (kr=%d)", prots[i], bi.protection, kr);
		CHECK(((unsigned char *)(uintptr_t)dst)[0] == 0xc3 && ((unsigned char *)(uintptr_t)dst)[sz - 1] == 0xc3, "the copy's contents differ from the source's");

		mach_vm_deallocate(mach_task_self(), dst, sz);
		mach_vm_deallocate(mach_task_self(), src, sz);
	}
	printf(failures ? "FAILED\n" : "PASS\n");
	return failures ? 1 : 0;
}
