// sys_getentropy() result handling, checked on the host with a scripted
// linux_syscall().
//
// The emulation stored the getrandom() result in an int and compared it with
// the unsigned size. A negative errno (EFAULT, EINTR, EINVAL...) was converted
// to a huge unsigned value, so `ret < size` was false and the function
// returned 0 with the caller's buffer unfilled: a silent failure in the seed
// source of arc4random(). It must fail with the errno, and a short read must
// keep failing with EIO.
//
// Build on any Linux host, with DARLING_INC a directory that holds a
// `darling/emulation` link to darling/src/libsystem_kernel/emulation/include:
//   cc -D__arm64__ -I$DARLING_INC -o getentropy-host darling/tests/getentropy-host.c
// (the -D only selects the Linux syscall table the emulation headers use).
// Exits 0 on success, non-zero on failure.

#include <errno.h>
#include <stdio.h>

// The emulation has no libc: provide what getentropy.c links against.
static long scripted_ret;
static int syscall_calls;
long linux_syscall(long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)nr;
	syscall_calls++;
	return scripted_ret;
}
// Identity except ENOSYS (Linux 38, BSD 78), so a dropped conversion is visible.
int errno_linux_to_bsd(int err) { return err == -38 ? -78 : err; }

#include "../src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/misc/getentropy.c"

static int failures;

static void expect(const char *what, long ret, unsigned long size, long want)
{
	char buf[1];
	scripted_ret = ret;
	long got = sys_getentropy(buf, size);
	if (got != want) {
		printf("FAIL: %s: getrandom=%ld size=%lu returned %ld, want %ld\n", what, ret, size, got, want);
		failures++;
	} else {
		printf("PASS: %s\n", what);
	}
}

int main(void)
{
	expect("full read succeeds", 32, 32, 0);
	expect("maximum 256-byte read succeeds", 256, 256, 0);
	expect("empty request succeeds", 0, 0, 0);
	expect("short read fails with EIO", 31, 32, -EIO);
	expect("empty read of a non-empty request fails with EIO", 0, 32, -EIO);
	expect("EFAULT is returned", -EFAULT, 32, -EFAULT);
	expect("EINTR is returned", -EINTR, 32, -EINTR);
	expect("a Linux errno is converted to the BSD value", -38, 32, -78);
	expect("EINVAL is returned", -EINVAL, 32, -EINVAL);
	expect("error with a size above LONG_MAX is returned", -EFAULT, ~0UL, -EFAULT);
	return failures != 0;
}
