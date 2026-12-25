// Host-only: the guest's clock reads go through the host kernel's vDSO, without a system call.
//
// The vDSO part of libsystem_kernel's clock_gettime.c (darling/src/libsystem_kernel/emulation/src/linux_premigration/ext)
// is cut out verbatim into the file named by CLOCK_VDSO_INC by run-vdso-clock.sh. The loader interface of mldr
// (struct elf_calls) is a stand-in that uses the host's dlopen and dlsym, as the real one does.
//
// The proof that no system call is made is a seccomp filter that makes the clock_gettime system call fail
// with EPERM: the raw system call (the control) must fail, and the vDSO read must still succeed.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>

struct elf_calls {
	void* (*dlopen)(const char* path);
	void* (*dlsym)(void* module, const char* name);
};

static void* host_dlopen(const char* path) { return dlopen(path, RTLD_NOW); }
static void* host_dlsym(void* module, const char* name) { return dlsym(module, name); }

static struct elf_calls host_calls = { host_dlopen, host_dlsym };
struct elf_calls* _elfcalls = &host_calls;

#include CLOCK_VDSO_INC

static int fails;
#define CHECK(c, what) do { int ok_ = (c); printf("%s %s\n", ok_ ? "PASS" : "FAIL", what); if (!ok_) fails++; } while (0)

static int64_t ns(const struct timespec* ts) { return (int64_t)ts->tv_sec * 1000000000LL + ts->tv_nsec; }

static double now_ns(void)
{
	struct timespec ts;
	syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &ts);
	return (double)ns(&ts);
}

// makes the clock_gettime system call (not the vDSO) fail with EPERM; returns 0 if the filter is in place
static int forbid_clock_gettime_syscall(void)
{
	struct sock_filter filter[] = {
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_clock_gettime, 0, 1),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
	};
	struct sock_fprog program = { sizeof(filter) / sizeof(filter[0]), filter };

	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
		return -1;
	return prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) == 0 ? 0 : -1;
}

int main(void)
{
	struct timespec vdso = {0}, sys = {0};

	__darling_vdso_clock_init();

	CHECK(__darling_vdso_clock_gettime(CLOCK_MONOTONIC, &vdso) == 0, "the vDSO entry point is found and reads CLOCK_MONOTONIC");
	CHECK(syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &sys) == 0 && llabs(ns(&sys) - ns(&vdso)) < 50000000LL,
		"the vDSO read agrees with the system call (50 ms)");

	int64_t last = ns(&vdso);
	int monotonic = 1;
	for (int i = 0; i < 100000; i++) {
		struct timespec now;
		if (__darling_vdso_clock_gettime(CLOCK_MONOTONIC, &now) != 0 || ns(&now) < last) {
			monotonic = 0;
			break;
		}
		last = ns(&now);
	}
	CHECK(monotonic, "100000 reads never go backwards");

	CHECK(__darling_vdso_clock_gettime(CLOCK_REALTIME, &vdso) == 0 && syscall(SYS_clock_gettime, CLOCK_REALTIME, &sys) == 0
		&& llabs(ns(&sys) - ns(&vdso)) < 50000000LL, "CLOCK_REALTIME agrees with the system call");
	CHECK(__darling_vdso_clock_gettime(12345, &vdso) != 0, "an unknown clock is left to the system call, which reports the error");

	const long n = 1000000;
	double t0 = now_ns();
	for (long i = 0; i < n; i++)
		__darling_vdso_clock_gettime(CLOCK_MONOTONIC, &vdso);
	double t1 = now_ns();
	for (long i = 0; i < n; i++)
		syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &sys);
	double t2 = now_ns();
	printf("vDSO read %.1f ns, system call %.1f ns\n", (t1 - t0) / n, (t2 - t1) / n);

	if (forbid_clock_gettime_syscall() != 0) {
		printf("SKIP seccomp is not available: cannot prove that the vDSO read makes no system call\n");
	} else {
		errno = 0;
		CHECK(syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &sys) == -1 && errno == EPERM, "[control] the clock_gettime system call is now refused");
		CHECK(__darling_vdso_clock_gettime(CLOCK_MONOTONIC, &vdso) == 0, "the vDSO read still works with the system call refused (it makes none)");
		// kern.boottime (sysctl_kern.c) compares these two on every query, so on every CLOCK_MONOTONIC read of libc
		CHECK(__darling_vdso_clock_gettime(CLOCK_BOOTTIME, &vdso) == 0 && __darling_vdso_clock_gettime(CLOCK_REALTIME, &vdso) == 0,
			"so do the reads of CLOCK_BOOTTIME and CLOCK_REALTIME");
	}

	printf("%s\n", fails ? "FAILED" : "all checks passed");
	return fails ? 1 : 0;
}
