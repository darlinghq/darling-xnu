// Copyright (C) 2026 Lubos Dolezel
//
// proc_pidinfo(PROC_PIDREGIONPATHINFO2): the region with the path of the vnode behind it.
//
// Observed on macOS 26.7.3 and 10.14.4 (x86_64, i386 alike): the call answers the first region that is backed by
// a vnode and that ends above the given address (the region containing the address when that one is a file
// mapping, otherwise the next file mapping above it). When no vnode-backed region ends above the address the call
// fails with EINVAL (proc_pidinfo returns 0).
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/proc_info.h>
#include <unistd.h>

#ifndef PROC_PIDREGIONPATHINFO2
#define PROC_PIDREGIONPATHINFO2 22
#endif

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static int query(int flavor, uint64_t addr, struct proc_regionwithpathinfo *ri, int *err)
{
	memset(ri, 0, sizeof(*ri));
	errno = 0;
	int r = proc_pidinfo(getpid(), flavor, addr, ri, sizeof(*ri));
	*err = errno;
	return r;
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	struct proc_regionwithpathinfo ri;
	int err;
	char path[PATH_MAX], real[PATH_MAX];
	uint32_t len = sizeof(path);
	_NSGetExecutablePath(path, &len);
	if (!realpath(path, real))
		strcpy(real, path);

	int fd = open(path, O_RDONLY);
	void *anon = mmap(NULL, 0x4000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	void *file = mmap(NULL, 0x1000, PROT_READ, MAP_PRIVATE, fd, 0);
	CHECK(anon != MAP_FAILED && file != MAP_FAILED, "mmap");

	// An address in a file mapping: that region, with the file's path.
	int r = query(PROC_PIDREGIONPATHINFO2, (uint64_t)(uintptr_t)file + 0x10, &ri, &err);
	CHECK(r == (int)sizeof(ri), "file mapping: ret=%d errno=%d", r, err);
	if (r == (int)sizeof(ri)) {
		CHECK(ri.prp_prinfo.pri_address <= (uint64_t)(uintptr_t)file && (uint64_t)(uintptr_t)file < ri.prp_prinfo.pri_address + ri.prp_prinfo.pri_size,
			"file mapping: region %#llx+%#llx does not contain %p", (unsigned long long)ri.prp_prinfo.pri_address, (unsigned long long)ri.prp_prinfo.pri_size, file);
		// Darling reports the path as the host sees it, which can differ from the guest's in a prefix: compare the name.
		const char *got = strrchr(ri.prp_vip.vip_path, '/'), *want = strrchr(real, '/');
		CHECK(got && want && strcmp(got, want) == 0, "file mapping: path '%s', want '%s'", ri.prp_vip.vip_path, real);
	}

	// An address in an anonymous mapping: the next vnode-backed region above it, never the anonymous one.
	r = query(PROC_PIDREGIONPATHINFO2, (uint64_t)(uintptr_t)anon + 0x10, &ri, &err);
	if (r == (int)sizeof(ri)) {
		CHECK(ri.prp_vip.vip_path[0] == '/', "anonymous mapping: answered a region without a path ('%s')", ri.prp_vip.vip_path);
		CHECK(ri.prp_prinfo.pri_address + ri.prp_prinfo.pri_size > (uint64_t)(uintptr_t)anon + 0x10, "anonymous mapping: region %#llx+%#llx lies below the address",
			(unsigned long long)ri.prp_prinfo.pri_address, (unsigned long long)ri.prp_prinfo.pri_size);
	} else {
		// no file mapping above this anonymous one
		CHECK(r == 0 && err == EINVAL, "anonymous mapping: ret=%d errno=%d, want a vnode region or EINVAL", r, err);
	}

	// PROC_PIDREGIONPATHINFO still answers the region that contains the address.
	r = query(PROC_PIDREGIONPATHINFO, (uint64_t)(uintptr_t)anon + 0x10, &ri, &err);
	CHECK(r == (int)sizeof(ri) && ri.prp_prinfo.pri_address <= (uint64_t)(uintptr_t)anon && (uint64_t)(uintptr_t)anon < ri.prp_prinfo.pri_address + ri.prp_prinfo.pri_size,
		"PROC_PIDREGIONPATHINFO on the anonymous mapping: ret=%d errno=%d region %#llx+%#llx", r, err, (unsigned long long)ri.prp_prinfo.pri_address, (unsigned long long)ri.prp_prinfo.pri_size);

	// Above every mapping there is nothing to answer.
	r = query(PROC_PIDREGIONPATHINFO2, ~0ULL - 0xfff, &ri, &err);
	CHECK(r == 0 && err == EINVAL, "above every mapping: ret=%d errno=%d, want 0 and EINVAL", r, err);

	printf(failures ? "FAILED\n" : "PASS\n");
	return failures ? 1 : 0;
}
