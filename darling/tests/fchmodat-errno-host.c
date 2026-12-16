// Exercise the production fchmodat handler and errno converter. Path preparation
// and the native syscall boundary are scripted; no file permissions are changed.
#include <stdio.h>
#include <sys/stat.h>
#include <sys/errno.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/fchmodat.h>

static int stat_result;
static unsigned stat_calls, chmod_calls;

long linux_syscall(long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	(void)a1; (void)a2; (void)a4; (void)a5; (void)a6;
	if (nr == __NR_newfstatat) {
		++stat_calls;
		if (stat_result < 0)
			return stat_result;
		*(struct linux_stat*)a3 = (struct linux_stat){ .st_mode = S_IFREG | 0600 };
		return 0;
	}
	if (nr == __NR_fchmodat) {
		++chmod_calls;
		return 0;
	}
	return -LINUX_ENOSYS;
}

int atfd(int fd) { return fd; }
int atflags_bsd_to_linux(int flags)
{
	return flags == BSD_AT_SYMLINK_NOFOLLOW ? LINUX_AT_SYMLINK_NOFOLLOW : LINUX_AT_INVALID;
}
int vchroot_expand(struct vchroot_expand_args* args) { (void)args; return 0; }

int main(void)
{
	const struct { int native_stat, result; unsigned chmod_calls; const char* name; } cases[] = {
		{-LINUX_ENOENT, -ENOENT, 0, "missing path preserves ENOENT without chmod"},
		{0, 0, 1, "ordinary file proceeds to chmod"},
	};
	unsigned failures = 0;
	for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		stat_result = cases[i].native_stat;
		stat_calls = chmod_calls = 0;
		long result = sys_fchmodat(57, "item", 0640, BSD_AT_SYMLINK_NOFOLLOW);
		int passed = result == cases[i].result && stat_calls == 1 &&
			chmod_calls == cases[i].chmod_calls;
		printf("%s: %s (result=%ld, stat=%u, chmod=%u)\n",
			passed ? "PASS" : "FAIL", cases[i].name, result, stat_calls, chmod_calls);
		failures += !passed;
	}
	return failures != 0;
}
