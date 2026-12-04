// Copyright (C) 2026 Lubos Dolezel
//
// The credentials reported for another process: proc_pidinfo(PROC_PIDT_SHORTBSDINFO) and
// sysctl(KERN_PROC_PID) report the process's own user and group ids, not those of the caller.
//
// A child changes its ids with setgid()/setuid() and then waits; the parent reads them back. Needs a user that may
// change ids (root on macOS, where the test is only meaningful when run that way: it skips itself otherwise).
#include <errno.h>
#include <libproc.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/proc_info.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static int check_ids(pid_t pid, uid_t want_uid, gid_t want_gid, const char *what)
{
	struct proc_bsdshortinfo si;
	memset(&si, 0, sizeof(si));
	int r = proc_pidinfo(pid, PROC_PIDT_SHORTBSDINFO, 0, &si, sizeof(si));
	CHECK(r == (int)sizeof(si), "%s: proc_pidinfo returned %d (errno %d)", what, r, errno);
	if (r == (int)sizeof(si)) {
		CHECK(si.pbsi_uid == want_uid && si.pbsi_ruid == want_uid && si.pbsi_svuid == want_uid, "%s: pbsi uids %u/%u/%u, want %u", what, si.pbsi_uid, si.pbsi_ruid, si.pbsi_svuid, want_uid);
		CHECK(si.pbsi_gid == want_gid && si.pbsi_rgid == want_gid && si.pbsi_svgid == want_gid, "%s: pbsi gids %u/%u/%u, want %u", what, si.pbsi_gid, si.pbsi_rgid, si.pbsi_svgid, want_gid);
	}

	int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, pid };
	struct kinfo_proc kp;
	size_t len = sizeof(kp);
	memset(&kp, 0, sizeof(kp));
	r = sysctl(mib, 4, &kp, &len, NULL, 0);
	CHECK(r == 0 && len >= sizeof(kp), "%s: sysctl(KERN_PROC_PID) r=%d errno=%d len=%zu", what, r, errno, len);
	if (r == 0) {
		CHECK(kp.kp_eproc.e_pcred.p_ruid == want_uid && kp.kp_eproc.e_pcred.p_svuid == want_uid, "%s: kinfo_proc p_ruid/p_svuid %u/%u, want %u", what, kp.kp_eproc.e_pcred.p_ruid, kp.kp_eproc.e_pcred.p_svuid, want_uid);
		CHECK(kp.kp_eproc.e_pcred.p_rgid == want_gid && kp.kp_eproc.e_pcred.p_svgid == want_gid, "%s: kinfo_proc p_rgid/p_svgid %u/%u, want %u", what, kp.kp_eproc.e_pcred.p_rgid, kp.kp_eproc.e_pcred.p_svgid, want_gid);
		CHECK(kp.kp_eproc.e_ucred.cr_uid == want_uid, "%s: kinfo_proc cr_uid %u, want %u", what, kp.kp_eproc.e_ucred.cr_uid, want_uid);
	}
	return failures;
}

static void run(uid_t uid, gid_t gid, const char *what)
{
	int up[2], go[2];
	pipe(up);
	pipe(go);
	pid_t pid = fork();
	if (pid == 0) {
		char c = 0;
		if (setgid(gid) != 0 || setuid(uid) != 0) {
			write(up[1], "x", 1);
			_exit(2);
		}
		write(up[1], "k", 1);
		read(go[0], &c, 1); // hold until the parent is done (the parent can no longer signal a child with other ids)
		_exit(0);
	}
	char c = 0;
	read(up[0], &c, 1);
	if (c == 'k') {
		check_ids(pid, uid, gid, what);
	} else {
		printf("note: this user cannot change its ids (%s); check skipped\n", what);
	}
	write(go[1], "q", 1);
	int st;
	waitpid(pid, &st, 0);
	close(up[0]);
	close(up[1]);
	close(go[0]);
	close(go[1]);
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	run(4242, 4343, "child with ids 4242/4343");
	run(4294967294u, 4294967294u, "child as nobody");
	printf(failures ? "FAILED\n" : "PASS\n");
	return failures ? 1 : 0;
}
