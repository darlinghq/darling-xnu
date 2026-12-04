// KERN_PROC lists a zombie child.
//
// A child that has exited but not been waited for is no longer known to
// darlingserver, so asking whether it is 64-bit fails. The kern.proc sysctls
// skipped every process that question failed for, zombies included, so a
// parent polling KERN_PROC_PID for its exited child found nothing (macOS lists
// it with p_stat SZOMB until it is reaped).
//
// Build inside Darling or cross-compile against the SDK:
//   clang -o sysctl-kern-proc-zombie darling/tests/sysctl-kern-proc-zombie.c
// Exits 0 on success, non-zero on failure.

#include <signal.h>
#include <stdio.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

static int child_state(pid_t pid, int *stat)
{
	int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
	struct kinfo_proc kp;
	size_t len = sizeof(kp);
	if (sysctl(mib, 4, &kp, &len, NULL, 0) != 0)
		return -1;
	if (len < sizeof(kp))
		return 0;
	*stat = kp.kp_proc.p_stat;
	return 1;
}

int main(void)
{
	pid_t pid = fork();
	if (pid < 0) {
		perror("fork");
		return 1;
	}
	if (pid == 0)
		_exit(0);

	// wait until it has exited, leaving it unreaped
	siginfo_t si;
	if (waitid(P_PID, pid, &si, WEXITED | WNOWAIT) != 0) {
		perror("waitid");
		return 1;
	}

	int failed = 0, stat = 0;
	int found = child_state(pid, &stat);
	if (found != 1) {
		fprintf(stderr, "FAIL: KERN_PROC_PID did not list the zombie child (%d)\n", found);
		failed = 1;
	} else if (stat != SZOMB) {
		fprintf(stderr, "FAIL: zombie child p_stat = %d, expected SZOMB\n", stat);
		failed = 1;
	}

	waitpid(pid, NULL, 0);
	if (child_state(pid, &stat) == 1) {
		fprintf(stderr, "FAIL: KERN_PROC_PID still lists the child after it was reaped\n");
		failed = 1;
	}

	if (!failed)
		printf("PASS\n");
	return failed;
}
