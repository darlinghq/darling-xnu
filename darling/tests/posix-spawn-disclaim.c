// Copyright (C) 2026 Darling contributors
//
// posix_spawn() with the spawn policy that libquarantine's responsibility_spawnattrs_setdisclaim() sets: the new program is
// its own responsible process, and that of its children. The policy is set directly here, so that the test does not depend
// on libquarantine; the behaviour itself is compared with macOS in the darling repository
// (tests/src/responsibility-disclaim.c). A program of the host, which cannot carry the policy, starts without it.
// Prints PASS or FAIL lines; exits with the number of failures.
#include <errno.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <spawn_private.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define DISCLAIM_POLICY "org.darlinghq.disclaim" // darlingserver/spawn-responsibility.h

extern char **environ;
extern int __darling_get_process_responsibility(pid_t pid, pid_t *responsible_pid);

static char self[4096];
static int failures;

static void check(const char *what, int got, int want)
{
	printf("%s: %s (%d)\n", got == want ? "PASS" : "FAIL", what, got);
	failures += got != want;
}

static int spawn(const char *program, char *mode, short flags, size_t length, pid_t *pid)
{
	posix_spawnattr_t attrs;
	char *argv[] = { self, mode, NULL };

	posix_spawnattr_init(&attrs);
	posix_spawnattr_setflags(&attrs, flags);
	posix_spawnattr_setmacpolicyinfo_np(&attrs, DISCLAIM_POLICY, NULL, length);
	int error = posix_spawn(pid, program, NULL, &attrs, argv, environ);
	posix_spawnattr_destroy(&attrs);
	return error;
}

static int run(char *mode, size_t length)
{
	pid_t pid;
	int status;
	if (spawn(self, mode, 0, length, &pid) != 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
		return -1;
	return WEXITSTATUS(status);
}

int main(int argc, char **argv)
{
	uint32_t size = sizeof(self);
	pid_t pid = -1, responsible = 0;

	alarm(30);
	_NSGetExecutablePath(self, &size);
	if (argc > 1 && strcmp(argv[1], "who") == 0) // is the parent responsible for this process?
		return __darling_get_process_responsibility(getpid(), &responsible) != 0 ? 100 : responsible == getppid();
	if (argc > 1 && strcmp(argv[1], "child") == 0)
		return run("who", 0);
	if (argc > 1 && strcmp(argv[1], "replace") == 0)
		return spawn(self, "child", POSIX_SPAWN_SETEXEC, 1, NULL);
	if (argc > 1 && strcmp(argv[1], "replace-fails") == 0)
		return spawn("/nonexistent", "child", POSIX_SPAWN_SETEXEC, 1, NULL) == ENOENT ? run("who", 0) : 100;

	check("the child of a disclaimed program", run("child", 1), 1);
	check("the child of any other program", run("child", 0), 0);
	check("a process that replaces itself", run("replace", 0), 1);
	check("a replacement that fails changes nothing", run("replace-fails", 0), 0);

	// a Linux program is no process of the guest, so there is nothing to record for it, but it still starts
	int status = -1;
	check("a program of the host starts", spawn("/Volumes/SystemRoot/bin/true", "", 0, 1, &pid), 0);
	check("and runs", pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) ? WEXITSTATUS(status) : -1, 0);
	return failures;
}
