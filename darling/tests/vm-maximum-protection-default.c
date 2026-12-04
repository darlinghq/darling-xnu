// Copyright (C) 2026 Lubos Dolezel
//
// Without DARLING_ENFORCE_MAX_PROTECTION, Darling does not enforce the maximum protection (macOS does): requests
// above a lowered maximum, or above the main executable's segment maximum, succeed, and mach_vm_protect with
// set_maximum applies the protection as it always did. macOS answers these differently, so the test only runs in
// Darling (it skips itself elsewhere); when the variable is set it unsets it and runs again, because the loader
// reads it at startup.
#include <errno.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define PG 0x1000
static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	(void)argc;
	if (access("/Volumes/SystemRoot", F_OK) != 0) {
		printf("note: not Darling, skipped\nPASS\n");
		return 0;
	}
	if (getenv("DARLING_ENFORCE_MAX_PROTECTION")) {
		char path[4096];
		uint32_t len = sizeof(path);
		unsetenv("DARLING_ENFORCE_MAX_PROTECTION");
		if (_NSGetExecutablePath(path, &len) == 0)
			execv(path, argv);
		printf("FAIL: cannot run again without the switch\n");
		return 1;
	}
	kern_return_t kr;
	char *p = mmap(NULL, 2 * PG, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	kr = mach_vm_protect(mach_task_self(), (mach_vm_address_t)(uintptr_t)p, PG, TRUE, VM_PROT_READ);
	CHECK(kr == KERN_SUCCESS, "set maximum read-only: kr=%d", kr);
	errno = 0;
	int r = mprotect(p, PG, PROT_READ | PROT_WRITE);
	CHECK(r == 0, "mprotect(rw) above a lowered maximum: r=%d errno=%d, want success", r, errno);
	kr = mach_vm_protect(mach_task_self(), (mach_vm_address_t)(uintptr_t)p, PG, FALSE, VM_PROT_READ | VM_PROT_WRITE);
	CHECK(kr == KERN_SUCCESS, "mach_vm_protect(rw) above a lowered maximum: kr=%d", kr);
	kr = mach_vm_protect(mach_task_self(), (mach_vm_address_t)(uintptr_t)p, PG, TRUE, VM_PROT_READ | VM_PROT_WRITE);
	CHECK(kr == KERN_SUCCESS, "raising the maximum: kr=%d", kr);
	p[0] = 1;

	// the main executable's __TEXT (maximum r-x on x86_64): rwx is accepted and keeps the page executable
	void *t = (void *)((uintptr_t)_dyld_get_image_header(0) & ~(uintptr_t)(PG - 1));
	kr = mach_vm_protect(mach_task_self(), (mach_vm_address_t)(uintptr_t)t, PG, FALSE, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
	CHECK(kr == KERN_SUCCESS, "mach_vm_protect(rwx) on the main executable's __TEXT: kr=%d", kr);
	mach_vm_protect(mach_task_self(), (mach_vm_address_t)(uintptr_t)t, PG, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);

	printf(failures ? "FAILED\n" : "PASS\n");
	return failures ? 1 : 0;
}
