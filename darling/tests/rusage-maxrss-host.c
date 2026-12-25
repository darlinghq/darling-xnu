// Exercise the production getrusage and wait4 handlers: Linux reports ru_maxrss in kilobytes, Darwin in bytes.
// The Linux syscall is scripted and writes a struct rusage as 18 longs, ru_maxrss being the fifth (after the two
// timevals). The handlers are built with the host's <sys/resource.h>, so Darwin's struct layout is not tested here.
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/errno.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/impl/misc/getrusage.h>
#include <darling/emulation/xnu_syscall/bsd/impl/process/wait4.h>

#define WORDS 18
#define MAXRSS 4

static long kernel_result, kernel_maxrss, tracee_result;
static int failures;

long linux_syscall(long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	(void)a3; (void)a5; (void)a6;
	long* out = (long*)(nr == __NR_getrusage ? a2 : a4);
	bool wrote = nr == __NR_getrusage ? kernel_result == 0 : kernel_result > 0;
	if (wrote && nr == __NR_wait4 && a2 != 0)
		*(int*)a2 = 0; // exited with status 0
	if (wrote && out != NULL) {
		for (int i = 0; i < WORDS; i++)
			out[i] = 100 + i;
		out[MAXRSS] = kernel_maxrss;
	}
	(void)a1;
	return kernel_result;
}

long pthread_cancelable_syscall_restart(long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	return linux_syscall(a1, a2, a3, a4, a5, a6, nr);
}

int pthread_testcancel_presyscall(void) { return 0; }
bool ptrace_has_tracee(int pid) { (void)pid; return false; }
long ptrace_wait_tracee(int pid, int* status, int nohang) { (void)pid; (void)status; (void)nohang; return tracee_result; }
long ptrace_wait_tracee_stop(int pid, int* status) { (void)pid; (void)status; return 0; }
void ptrace_forget_tracee(int pid) { (void)pid; }
int signum_linux_to_bsd(int signum) { return signum; }
int dserver_rpc_stopped_at_start(int pid, bool* stopped) { (void)pid; *stopped = false; return 0; }

// buf holds 7 in every word before the call; filled says whether the kernel wrote it
static void check(const char* name, long ret, long want_ret, const long* buf, bool filled, long want_maxrss)
{
	bool ok = ret == want_ret;
	for (int i = 0; i < WORDS; i++) {
		long want = !filled ? 7 : i == MAXRSS ? want_maxrss : 100 + i;
		ok = ok && buf[i] == want;
	}
	if (!ok) {
		printf("FAIL %s: returned %ld (want %ld), ru_maxrss %ld (want %ld)\n",
		       name, ret, want_ret, buf[MAXRSS], filled ? want_maxrss : 7);
		failures++;
	}
}

static long* reset(long* buf, long result, long maxrss)
{
	for (int i = 0; i < WORDS; i++)
		buf[i] = 7;
	kernel_result = result;
	kernel_maxrss = maxrss;
	return buf;
}

int main(void)
{
	long buf[WORDS];
	long ret;
	const long limit = __LONG_MAX__ / 1024;

	ret = sys_getrusage(0, reset(buf, 0, 2048));
	check("getrusage self", ret, 0, buf, true, 2048 * 1024);
	ret = sys_getrusage(-1, reset(buf, 0, 3));
	check("getrusage children", ret, 0, buf, true, 3 * 1024);
	ret = sys_getrusage(0, reset(buf, 0, limit));
	check("largest exact value", ret, 0, buf, true, limit * 1024);
	ret = sys_getrusage(0, reset(buf, 0, limit + 1));
	check("overflow saturates", ret, 0, buf, true, __LONG_MAX__);
	ret = sys_getrusage(9, reset(buf, -LINUX_EINVAL, 2048));
	check("getrusage error", ret, -EINVAL, buf, false, 0);
	reset(buf, -LINUX_EFAULT, 2048);
	ret = sys_getrusage(0, NULL);
	check("getrusage NULL", ret, -EFAULT, buf, false, 0);

	int status;
	ret = sys_wait4(-1, &status, 0, reset(buf, 42, 2048));
	check("wait4", ret, 42, buf, true, 2048 * 1024);
	ret = sys_wait4_nocancel(-1, NULL, 0, reset(buf, 42, 5));
	check("wait4 nocancel", ret, 42, buf, true, 5 * 1024);
	reset(buf, 42, 2048);
	ret = sys_wait4(-1, &status, 0, NULL);
	check("wait4 NULL", ret, 42, buf, false, 0);
	ret = sys_wait4(-1, &status, 1 /* WNOHANG */, reset(buf, 0, 2048));
	check("wait4 WNOHANG", ret, 0, buf, false, 0);
	ret = sys_wait4(-1, &status, 0, reset(buf, -LINUX_EINTR, 2048));
	check("wait4 error", ret, -EINTR, buf, false, 0);
	// a traced process that is not a Linux child: nothing fills rusage
	tracee_result = 43;
	ret = sys_wait4(43, &status, 0, reset(buf, -LINUX_ECHILD, 2048));
	check("wait4 tracee", ret, 43, buf, false, 0);

	if (failures == 0)
		printf("rusage-maxrss: PASS\n");
	return failures != 0;
}
