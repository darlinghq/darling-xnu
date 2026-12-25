// getiopolicy_np() must return what setiopolicy_np() stored, in the scope it was stored for, and refuse what macOS
// refuses: unknown types, scopes and policies, and (for a process that is not root) the privileged types.
// The scope and validation checks were observed on macOS 26.7.3 with a non-root process.
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

// private in the SDK header (xnu bsd/sys/resource.h under PRIVATE)
#define IOPOL_TYPE_VFS_HFS_CASE_SENSITIVITY 1
#define IOPOL_VFS_HFS_CASE_SENSITIVITY_DEFAULT 0
#define IOPOL_VFS_HFS_CASE_SENSITIVITY_FORCE_CASE_SENSITIVE 1

static void expect(int condition, const char* what)
{
	if (!condition) {
		printf("FAIL: %s (errno %d)\n", what, errno);
		exit(1);
	}
}

static int get(int type, int scope)
{
	errno = 0;
	return getiopolicy_np(type, scope);
}

static int set(int type, int scope, int policy)
{
	errno = 0;
	return setiopolicy_np(type, scope, policy);
}

static int thread_sees_default;

static void* other_thread(void* unused)
{
	// the policy another thread set for itself is not seen here
	thread_sees_default = get(IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES, IOPOL_SCOPE_THREAD) == IOPOL_MATERIALIZE_DATALESS_FILES_DEFAULT &&
	                      get(IOPOL_TYPE_VFS_ATIME_UPDATES, IOPOL_SCOPE_THREAD) == IOPOL_ATIME_UPDATES_DEFAULT;
	return NULL;
}

int main(int argc, char** argv)
{
	const int materialize = IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES;
	if (argc == 2 && strcmp(argv[1], "--check-exec-policy") == 0) {
		expect(get(materialize, IOPOL_SCOPE_PROCESS) == IOPOL_MATERIALIZE_DATALESS_FILES_OFF,
			"new image retains the process's dataless policy");
		expect(get(materialize, IOPOL_SCOPE_THREAD) == IOPOL_MATERIALIZE_DATALESS_FILES_DEFAULT,
			"new image has no inherited thread policy");
		return 0;
	}

	// process scope: a process that has not set it reads ON; setting DEFAULT for the process reads back as OFF
	expect(get(materialize, IOPOL_SCOPE_PROCESS) == IOPOL_MATERIALIZE_DATALESS_FILES_ON, "process default reads ON");
	expect(set(materialize, IOPOL_SCOPE_PROCESS, IOPOL_MATERIALIZE_DATALESS_FILES_OFF) == 0, "set process OFF");
	expect(get(materialize, IOPOL_SCOPE_PROCESS) == IOPOL_MATERIALIZE_DATALESS_FILES_OFF, "get process OFF");
	expect(set(materialize, IOPOL_SCOPE_PROCESS, IOPOL_MATERIALIZE_DATALESS_FILES_ON) == 0, "set process ON");
	expect(get(materialize, IOPOL_SCOPE_PROCESS) == IOPOL_MATERIALIZE_DATALESS_FILES_ON, "get process ON");
	expect(set(materialize, IOPOL_SCOPE_PROCESS, IOPOL_MATERIALIZE_DATALESS_FILES_DEFAULT) == 0, "set process DEFAULT");
	expect(get(materialize, IOPOL_SCOPE_PROCESS) == IOPOL_MATERIALIZE_DATALESS_FILES_OFF, "process DEFAULT reads back as OFF");

	// thread scope: stored per thread and independent of the process scope
	expect(get(materialize, IOPOL_SCOPE_THREAD) == IOPOL_MATERIALIZE_DATALESS_FILES_DEFAULT, "thread default inherits");
	expect(set(materialize, IOPOL_SCOPE_THREAD, IOPOL_MATERIALIZE_DATALESS_FILES_OFF) == 0, "set thread OFF");
	expect(get(materialize, IOPOL_SCOPE_THREAD) == IOPOL_MATERIALIZE_DATALESS_FILES_OFF, "get thread OFF");
	pid_t child = fork();
	expect(child >= 0, "fork for dataless policy inheritance");
	if (child == 0) {
		expect(get(materialize, IOPOL_SCOPE_PROCESS) == IOPOL_MATERIALIZE_DATALESS_FILES_OFF,
			"fork child inherits dataless policy");
		char* args[] = {argv[0], "--check-exec-policy", NULL};
		execvp(args[0], args);
		_exit(2);
	}
	int status;
	expect(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
		"dataless policy survives exec");
	expect(set(IOPOL_TYPE_VFS_ATIME_UPDATES, IOPOL_SCOPE_THREAD, IOPOL_ATIME_UPDATES_OFF) == 0, "set thread atime OFF");
	pthread_t thread;
	expect(pthread_create(&thread, NULL, other_thread, NULL) == 0, "create thread");
	pthread_join(thread, NULL);
	expect(thread_sees_default, "another thread does not see this thread's policies");
	expect(get(IOPOL_TYPE_VFS_ATIME_UPDATES, IOPOL_SCOPE_THREAD) == IOPOL_ATIME_UPDATES_OFF, "atime thread policy kept");
	expect(get(IOPOL_TYPE_VFS_ATIME_UPDATES, IOPOL_SCOPE_PROCESS) == IOPOL_ATIME_UPDATES_DEFAULT, "atime process policy untouched");
	expect(set(materialize, IOPOL_SCOPE_THREAD, IOPOL_MATERIALIZE_DATALESS_FILES_DEFAULT) == 0, "set thread DEFAULT");
	expect(get(materialize, IOPOL_SCOPE_THREAD) == IOPOL_MATERIALIZE_DATALESS_FILES_DEFAULT, "thread DEFAULT");

	// the other types
	expect(set(IOPOL_TYPE_VFS_TRIGGER_RESOLVE, IOPOL_SCOPE_PROCESS, IOPOL_VFS_TRIGGER_RESOLVE_OFF) == 0, "set trigger resolve OFF");
	expect(get(IOPOL_TYPE_VFS_TRIGGER_RESOLVE, IOPOL_SCOPE_PROCESS) == IOPOL_VFS_TRIGGER_RESOLVE_OFF, "get trigger resolve OFF");
	// disk policies read back as xnu's throttle tiers do: tier 0 (unset, DEFAULT or IMPORTANT) is DEFAULT, and a thread
	// reads its own value, never the process's (osfmk/kern/task_policy.c proc_tier_to_iopol)
	expect(get(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS) == IOPOL_DEFAULT, "unset disk process policy is DEFAULT");
	expect(get(IOPOL_TYPE_DISK, IOPOL_SCOPE_THREAD) == IOPOL_DEFAULT, "unset disk thread policy is DEFAULT");
	expect(set(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS, IOPOL_THROTTLE) == 0, "set disk process THROTTLE");
	expect(get(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS) == IOPOL_THROTTLE, "get disk process THROTTLE");
	expect(get(IOPOL_TYPE_DISK, IOPOL_SCOPE_THREAD) == IOPOL_DEFAULT, "a thread without its own disk policy does not read the process's");
	expect(set(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS, IOPOL_IMPORTANT) == 0, "set disk process IMPORTANT");
	expect(get(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS) == IOPOL_DEFAULT, "IMPORTANT is tier 0 and reads back as DEFAULT");
	expect(set(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS, IOPOL_PASSIVE) == 0 && get(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS) == IOPOL_PASSIVE, "PASSIVE reads back");
	expect(set(IOPOL_TYPE_DISK, IOPOL_SCOPE_THREAD, IOPOL_UTILITY) == 0, "set disk thread UTILITY");
	expect(get(IOPOL_TYPE_DISK, IOPOL_SCOPE_THREAD) == IOPOL_UTILITY, "get disk thread UTILITY");
	expect(set(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS, IOPOL_DEFAULT) == 0, "set disk process DEFAULT");
	expect(get(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS) == IOPOL_DEFAULT, "disk process DEFAULT");
	expect(get(IOPOL_TYPE_DISK, IOPOL_SCOPE_DARWIN_BG) == IOPOL_UTILITY, "an unset background disk policy reads UTILITY");
	expect(set(IOPOL_TYPE_DISK, IOPOL_SCOPE_DARWIN_BG, IOPOL_DEFAULT) == 0 && get(IOPOL_TYPE_DISK, IOPOL_SCOPE_DARWIN_BG) == IOPOL_UTILITY,
	       "the background scope's DEFAULT is UTILITY");
	expect(set(IOPOL_TYPE_DISK, IOPOL_SCOPE_DARWIN_BG, IOPOL_IMPORTANT) == -1 && errno == EINVAL, "IMPORTANT is not valid for the background scope");
	if (geteuid() != 0) {
		expect(set(IOPOL_TYPE_VFS_HFS_CASE_SENSITIVITY, IOPOL_SCOPE_PROCESS, IOPOL_VFS_HFS_CASE_SENSITIVITY_FORCE_CASE_SENSITIVE) == -1 && errno == EPERM,
		       "a privileged type is refused to a non-root process");
		expect(get(IOPOL_TYPE_VFS_HFS_CASE_SENSITIVITY, IOPOL_SCOPE_PROCESS) == IOPOL_VFS_HFS_CASE_SENSITIVITY_DEFAULT, "and stays DEFAULT");
	}

	// what xnu refuses
	{
		struct { int scope; int type; int policy; } param = { IOPOL_SCOPE_PROCESS, materialize, 0 };
		errno = 0;
		expect(syscall(SYS_iopolicysys, 99, &param) == -1 && errno == EINVAL, "unknown command");
	}
	{
		struct { int scope; int type; int policy; } mtime = { IOPOL_SCOPE_PROCESS, 8 /* IOPOL_TYPE_VFS_SKIP_MTIME_UPDATE */, 0 };
		errno = 0;
		expect(syscall(SYS_iopolicysys, 99, &mtime) == -1 && errno == EINVAL, "unknown command for the mtime type");
	}
	if (geteuid() != 0) {
		// the checks run in this order: scope (EINVAL), then policy (EINVAL), then privilege (EPERM); the permissions type
		// refuses with EPERM before it looks at the policy, and the permissions and mtime types accept the thread scope
		expect(set(IOPOL_TYPE_VFS_IGNORE_PERMISSIONS, IOPOL_SCOPE_PROCESS, 5) == -1 && errno == EPERM, "permissions: privilege before policy");
		expect(set(IOPOL_TYPE_VFS_IGNORE_PERMISSIONS, IOPOL_SCOPE_THREAD, 1) == -1 && errno == EPERM, "permissions: thread scope is valid");
		expect(set(IOPOL_TYPE_VFS_IGNORE_PERMISSIONS, IOPOL_SCOPE_DARWIN_BG, 1) == -1 && errno == EINVAL, "permissions: background scope is invalid");
		expect(set(IOPOL_TYPE_VFS_SKIP_MTIME_UPDATE, IOPOL_SCOPE_PROCESS, 5) == -1 && errno == EINVAL, "mtime: policy before privilege");
		expect(set(IOPOL_TYPE_VFS_SKIP_MTIME_UPDATE, IOPOL_SCOPE_PROCESS, 1) == -1 && errno == EPERM, "mtime: privilege");
		expect(set(IOPOL_TYPE_VFS_SKIP_MTIME_UPDATE, IOPOL_SCOPE_THREAD, 1) == -1 && errno == EPERM, "mtime: thread scope is valid");
		expect(set(IOPOL_TYPE_VFS_HFS_CASE_SENSITIVITY, IOPOL_SCOPE_PROCESS, 5) == -1 && errno == EINVAL, "case sensitivity: policy before privilege");
		expect(set(IOPOL_TYPE_VFS_HFS_CASE_SENSITIVITY, IOPOL_SCOPE_PROCESS, 0) == -1 && errno == EPERM, "case sensitivity: DEFAULT is privileged too");
		expect(set(IOPOL_TYPE_VFS_HFS_CASE_SENSITIVITY, IOPOL_SCOPE_THREAD, 1) == -1 && errno == EINVAL, "case sensitivity has no thread scope");
	}
	expect(set(IOPOL_TYPE_DISK, 7, IOPOL_THROTTLE) == -1 && errno == EINVAL, "unknown disk scope");
	expect(set(IOPOL_TYPE_VFS_ATIME_UPDATES, IOPOL_SCOPE_PROCESS, 5) == -1 && errno == EINVAL, "unknown policy for a flag type");
	expect(set(IOPOL_TYPE_VFS_TRIGGER_RESOLVE, IOPOL_SCOPE_PROCESS, 5) == -1 && errno == EINVAL, "unknown policy for another flag type");
	// getiopolicy_np() overwrites errno with the stub's -1 (libsyscall/wrappers/getiopolicy_np.c), so only the result is checked for a get
	expect(get(materialize, 9) == -1, "unknown scope on get");
	expect(set(materialize, IOPOL_SCOPE_PROCESS, 7) == -1 && errno == EINVAL, "unknown policy on set");
	expect(get(99, IOPOL_SCOPE_PROCESS) == -1, "unknown type");
	expect(get(IOPOL_TYPE_VFS_TRIGGER_RESOLVE, IOPOL_SCOPE_THREAD) == -1, "trigger resolve has no thread scope");
	expect(set(IOPOL_TYPE_VFS_ATIME_UPDATES, IOPOL_SCOPE_DARWIN_BG, IOPOL_ATIME_UPDATES_OFF) == -1 && errno == EINVAL, "atime has no background scope");

	printf("PASS: I/O policies are remembered per scope and invalid requests are refused\n");
	return 0;
}
