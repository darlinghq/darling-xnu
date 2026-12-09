// Host unit test for errno_linux_to_bsd().
//
// Build from darling-xnu root with DARLING_INC containing:
//   darling/emulation -> <repo>/darling/src/libsystem_kernel/emulation/include
//   sys/errno.h -> <repo>/bsd/sys/errno.h
// Exits 0 on success.

#include <limits.h>
#include <stdio.h>

// Host glibc headers skip Darwin's bsd/sys/cdefs.h via the shared header guard;
// set libsystem_kernel's Darwin feature macros before pulling in bsd/sys/errno.h.
#define __DARWIN_UNIX03 1
#define __DARWIN_C_LEVEL 900000L

#include <darling/emulation/conversion/duct_errno.h>
#include "../src/libsystem_kernel/emulation/src/conversion/errno.c"

static int failures;

static void check_eq(const char* name, int input, int want)
{
	int got = errno_linux_to_bsd(input);
	if (got != want) {
		printf("FAIL: %s (input=%d): got %d, want %d\n", name, input, got, want);
		failures++;
	}
}

int main(void)
{
	if (EOPNOTSUPP != 102) {
		printf("FAIL: expected UNIX03 EOPNOTSUPP == 102, got %d\n", EOPNOTSUPP);
		failures++;
	}
	check_eq("zero", 0, 0);
	check_eq("EPERM", LINUX_EPERM, EPERM);
	check_eq("neg EPERM", -LINUX_EPERM, -EPERM);
	check_eq("E2BIG", LINUX_E2BIG, E2BIG);
	check_eq("ENETRESET not overwritten by LINUX_ENOTSUP", LINUX_ENETRESET, ENETRESET);
	check_eq("neg ENETRESET", -LINUX_ENETRESET, -ENETRESET);
	check_eq("ENOTSUP / EOPNOTSUPP", LINUX_EOPNOTSUPP, EOPNOTSUPP);
	check_eq("ENOTSUP alias matches LINUX_EOPNOTSUPP", LINUX_ENOTSUP, EOPNOTSUPP);
	check_eq("ENONET", LINUX_ENONET, ENETDOWN);
	check_eq("ECOMM mapped to EIO", LINUX_ECOMM, EIO);
	check_eq("neg ECOMM mapped to -EIO", -LINUX_ECOMM, -EIO);
	check_eq("ECHRNG mapped to EIO", LINUX_ECHRNG, EIO);
	check_eq("EBADE mapped to EIO", LINUX_EBADE, EIO);
	check_eq("ERESTART mapped to EIO", LINUX_ERESTART, EIO);
	check_eq("EBADFD", LINUX_EBADFD, EBADF);
	check_eq("EUCLEAN", LINUX_EUCLEAN, EIO);
	check_eq("EREMOTEIO", LINUX_EREMOTEIO, EIO);
	check_eq("ENOMEDIUM", LINUX_ENOMEDIUM, ENXIO);
	check_eq("EMEDIUMTYPE", LINUX_EMEDIUMTYPE, EINVAL);
	check_eq("ENOKEY", LINUX_ENOKEY, EACCES);
	check_eq("neg ENOKEY", -LINUX_ENOKEY, -EACCES);
	check_eq("EKEYEXPIRED", LINUX_EKEYEXPIRED, EACCES);
	check_eq("EKEYREVOKED", LINUX_EKEYREVOKED, EACCES);
	check_eq("EKEYREJECTED", LINUX_EKEYREJECTED, EACCES);
	check_eq("EOWNERDEAD", LINUX_EOWNERDEAD, EOWNERDEAD);
	check_eq("ENOTRECOVERABLE", LINUX_ENOTRECOVERABLE, ENOTRECOVERABLE);
	check_eq("ERFKILL", LINUX_ERFKILL, ENETDOWN);
	check_eq("EHWPOISON", LINUX_EHWPOISON, EIO);
	check_eq("out-of-range positive fallback", 400, EIO);
	check_eq("out-of-range negative fallback", -400, -EIO);
	check_eq("huge value fallback", 999999, EIO);
	check_eq("INT_MIN safety", INT_MIN, -EIO);

	for (int i = 1; i <= 512; i++) {
		int pos = errno_linux_to_bsd(i);
		int neg = errno_linux_to_bsd(-i);
		if (pos <= 0 || pos > ELAST) {
			printf("FAIL: linux %d mapped out of Darwin range: %d\n", i, pos);
			failures++;
		}
		if (neg != -pos) {
			printf("FAIL: sign mismatch for %d: neg=%d pos=%d\n", i, neg, pos);
			failures++;
		}
	}

	if (failures)
		return 1;
	puts("errno-linux-to-bsd passed");
	return 0;
}
