// Copyright (C) 2026 Lubos Dolezel
//
// With DARLING_ENFORCE_MAX_PROTECTION set (the test sets it and runs itself again). The maximum protection of a memory range (mach_vm_protect with set_maximum, mprotect, mmap), and mlock() on
// pages that cannot be read.
//
// Observed on macOS 26.7.3 and 10.14.4 (x86_64 and i386):
//  - after the maximum of a range is lowered to read-only, a request for write access fails (mprotect: EACCES,
//    mach_vm_protect: KERN_PROTECTION_FAILURE), so does raising the maximum again; lowering the maximum below
//    the current protection lowers the current protection too; a range with maximum none is inaccessible
//    (mach_vm_region also reports the maximum; Darling does not yet, so only the current protection is checked);
//  - the pages next to the capped ones keep their own maximum;
//  - mach_vm_protect with VM_PROT_COPY gives a private copy that accepts the new protection;
//  - a mapping created over a capped range starts with the full maximum;
//  - the maximum protection of the main executable's segments is the one in its Mach-O header, so __TEXT (r-x)
//    cannot be made writable, while a dylib's __TEXT can be;
//  - mlock() succeeds on PROT_NONE pages and on a span with a PROT_NONE page in it.
#include <errno.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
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

static int region_prot(const void *a, int *cur, int *max)
{
	mach_vm_size_t sz = 0;
	vm_region_basic_info_data_64_t bi;
	mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
	mach_port_t obj;
	mach_vm_address_t ra = (mach_vm_address_t)(uintptr_t)a;
	if (mach_vm_region(mach_task_self(), &ra, &sz, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&bi, &cnt, &obj) != KERN_SUCCESS || ra > (mach_vm_address_t)(uintptr_t)a)
		return -1;
	*cur = bi.protection;
	*max = bi.max_protection;
	return 0;
}

static kern_return_t vmprot(void *a, size_t len, boolean_t set_max, vm_prot_t p)
{
	return mach_vm_protect(mach_task_self(), (mach_vm_address_t)(uintptr_t)a, len, set_max, p);
}

static int mp(void *a, size_t len, int prot, int *err)
{
	errno = 0;
	int r = mprotect(a, len, prot);
	*err = errno;
	return r;
}

// The maximum protection is enforced only when DARLING_ENFORCE_MAX_PROTECTION is set (on macOS it always is);
// the loader reads it at startup, so run again with it set.
int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	(void)argc;
#ifdef __APPLE__
	if (!getenv("DARLING_ENFORCE_MAX_PROTECTION")) {
		char path[4096];
		uint32_t len = sizeof(path);
		setenv("DARLING_ENFORCE_MAX_PROTECTION", "1", 1);
		if (_NSGetExecutablePath(path, &len) == 0)
			execv(path, argv);
		printf("FAIL: cannot run again with the switch set\n");
		return 1;
	}
#endif
	int err, cur, max, r;
	kern_return_t kr;

	char *p = mmap(NULL, 4 * PG, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	CHECK(p != MAP_FAILED, "mmap");

	// Lower the maximum of the first page to read-only.
	kr = vmprot(p, PG, TRUE, VM_PROT_READ);
	CHECK(kr == KERN_SUCCESS, "set maximum read-only: kr=%d", kr);
	CHECK(region_prot(p, &cur, &max) == 0 && cur == VM_PROT_READ, "page 0 after lowering the maximum: protection %d, want 1", cur);
	r = mp(p, PG, PROT_READ | PROT_WRITE, &err);
	CHECK(r == -1 && err == EACCES, "mprotect(rw) above the maximum: r=%d errno=%d, want -1 and EACCES", r, err);
	kr = vmprot(p, PG, FALSE, VM_PROT_READ | VM_PROT_WRITE);
	CHECK(kr == KERN_PROTECTION_FAILURE, "mach_vm_protect(rw) above the maximum: kr=%d, want %d", kr, KERN_PROTECTION_FAILURE);
	kr = vmprot(p, PG, TRUE, VM_PROT_READ | VM_PROT_WRITE);
	CHECK(kr == KERN_PROTECTION_FAILURE, "raising the maximum: kr=%d, want %d", kr, KERN_PROTECTION_FAILURE);
	kr = vmprot(p, PG, FALSE, VM_PROT_READ);
	CHECK(kr == KERN_SUCCESS, "mach_vm_protect(r) within the maximum: kr=%d", kr);
	// A request spanning a capped and an uncapped page fails as a whole and changes nothing.
	r = mp(p, 2 * PG, PROT_READ | PROT_WRITE, &err);
	CHECK(r == -1 && err == EACCES, "mprotect(rw) over a capped and an uncapped page: r=%d errno=%d, want -1 and EACCES", r, err);
	CHECK(region_prot(p + PG, &cur, &max) == 0 && cur == (VM_PROT_READ | VM_PROT_WRITE), "page 1: protection %d, want 3", cur);
	r = mp(p + PG, PG, PROT_READ | PROT_WRITE | PROT_EXEC, &err);
	CHECK(r == 0, "mprotect(rwx) on the uncapped page 1: r=%d errno=%d", r, err);
	mprotect(p + PG, PG, PROT_READ | PROT_WRITE);

	// A private copy accepts a protection above the old maximum.
	kr = vmprot(p, PG, FALSE, VM_PROT_COPY | VM_PROT_READ | VM_PROT_WRITE);
	CHECK(kr == KERN_SUCCESS, "mach_vm_protect(copy|rw): kr=%d", kr);
	CHECK(region_prot(p, &cur, &max) == 0 && cur == (VM_PROT_READ | VM_PROT_WRITE), "page 0 after the copy: protection %d, want 3", cur);
	p[0] = 1;

	// Maximum none.
	kr = vmprot(p + 2 * PG, PG, TRUE, VM_PROT_NONE);
	CHECK(kr == KERN_SUCCESS, "set maximum none: kr=%d", kr);
	CHECK(region_prot(p + 2 * PG, &cur, &max) == 0 && cur == 0, "page 2: protection %d, want 0", cur);
	r = mp(p + 2 * PG, PG, PROT_READ, &err);
	CHECK(r == -1 && err == EACCES, "mprotect(r) on a maximum-none page: r=%d errno=%d, want -1 and EACCES", r, err);

	// Lowering the maximum below the current protection lowers the current protection.
	char *q = mmap(NULL, PG, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
	if (q != MAP_FAILED) {
		kr = vmprot(q, PG, TRUE, VM_PROT_READ | VM_PROT_WRITE);
		CHECK(kr == KERN_SUCCESS, "lower the maximum of an rwx page to rw: kr=%d", kr);
		CHECK(region_prot(q, &cur, &max) == 0 && cur == (VM_PROT_READ | VM_PROT_WRITE), "rwx page after lowering the maximum: protection %d, want 3", cur);
		munmap(q, PG);
	}

	// A new mapping over a capped range has the full maximum again.
	munmap(p, PG);
	char *p2 = mmap(p, PG, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0);
	CHECK(p2 == p, "mmap over the unmapped page: %p", (void *)p2);
	r = mp(p, PG, PROT_READ | PROT_WRITE | PROT_EXEC, &err);
	CHECK(r == 0, "mprotect(rwx) on a new mapping over a capped range: r=%d errno=%d", r, err);

	// The main executable's __TEXT has the maximum protection of its segment command.
	{
		const void *mh = _dyld_get_image_header(0);
		int text_max = -1;
		unsigned long text_start = 0;
#ifdef __LP64__
		const struct mach_header_64 *h = mh;
		const struct load_command *lc = (const void *)(h + 1);
		for (unsigned i = 0; i < h->ncmds; i++, lc = (const void *)((const char *)lc + lc->cmdsize))
			if (lc->cmd == LC_SEGMENT_64 && strcmp(((const struct segment_command_64 *)lc)->segname, "__TEXT") == 0) {
				text_max = ((const struct segment_command_64 *)lc)->maxprot;
				text_start = (unsigned long)h;
			}
#else
		const struct mach_header *h = mh;
		const struct load_command *lc = (const void *)(h + 1);
		for (unsigned i = 0; i < h->ncmds; i++, lc = (const void *)((const char *)lc + lc->cmdsize))
			if (lc->cmd == LC_SEGMENT && strcmp(((const struct segment_command *)lc)->segname, "__TEXT") == 0) {
				text_max = ((const struct segment_command *)lc)->maxprot;
				text_start = (unsigned long)h;
			}
#endif
		CHECK(text_max >= 0, "no __TEXT segment command");
		if (text_max >= 0 && !(text_max & VM_PROT_WRITE)) {
			void *t = (void *)text_start;
			r = mp(t, PG, PROT_READ | PROT_WRITE, &err);
			CHECK(r == -1 && err == EACCES, "mprotect(rw) on the main executable's __TEXT (maximum %d): r=%d errno=%d, want -1 and EACCES", text_max, r, err);
			kr = vmprot(t, PG, FALSE, VM_PROT_READ | VM_PROT_WRITE);
			CHECK(kr == KERN_PROTECTION_FAILURE, "mach_vm_protect(rw) on the main executable's __TEXT: kr=%d, want %d", kr, KERN_PROTECTION_FAILURE);
			kr = vmprot(t, PG, FALSE, VM_PROT_COPY | VM_PROT_READ | VM_PROT_EXECUTE);
			CHECK(kr == KERN_SUCCESS, "mach_vm_protect(copy|rx) on the main executable's __TEXT: kr=%d", kr);
		} else {
			printf("note: this executable's __TEXT has maximum protection %d; the check is skipped\n", text_max);
		}
	}

	// A dylib's __TEXT is not capped: its page can be made writable and put back.
	{
		void *lt = (void *)((uintptr_t)&ttyslot & ~(uintptr_t)(PG - 1));
		r = mp(lt, PG, PROT_READ | PROT_WRITE, &err);
		CHECK(r == 0, "mprotect(rw) on a dylib's __TEXT page: r=%d errno=%d", r, err);
		mprotect(lt, PG, PROT_READ | PROT_EXEC);
	}

	// mlock() on pages that cannot be read.
	{
		void *n = mmap(NULL, 4 * PG, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
		errno = 0;
		r = mlock(n, 4 * PG);
		CHECK(r == 0, "mlock of PROT_NONE pages: r=%d errno=%d", r, errno);
		if (r == 0)
			munlock(n, 4 * PG);
		char *g = mmap(NULL, 4 * PG, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
		mprotect(g + PG, PG, PROT_NONE);
		errno = 0;
		r = mlock(g, 4 * PG);
		CHECK(r == 0, "mlock of a span with a PROT_NONE page: r=%d errno=%d", r, errno);
		if (r == 0)
			munlock(g, 4 * PG);
	}

	printf(failures ? "FAILED\n" : "PASS\n");
	return failures ? 1 : 0;
}
