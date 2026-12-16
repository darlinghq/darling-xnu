#include <dlfcn.h>
#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
typedef int (*set_dataless_policy)(posix_spawnattr_t*, int);

static int process_policy(void)
{
	return getiopolicy_np(IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES, IOPOL_SCOPE_PROCESS);
}

static int exited_successfully(pid_t child)
{
	int status;
	return child > 0 && waitpid(child, &status, 0) == child &&
		WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

int main(int argc, char** argv)
{
	const int on = IOPOL_MATERIALIZE_DATALESS_FILES_ON;
	const int off = IOPOL_MATERIALIZE_DATALESS_FILES_OFF;
	if (argc == 2 && strcmp(argv[1], "--child-off") == 0) {
		printf("spawned image policy=%d\n", process_policy());
		return process_policy() != off;
	}

	set_dataless_policy set_policy = (set_dataless_policy)dlsym(RTLD_DEFAULT,
		"posix_spawnattr_setdataless_iopolicy_np");
	if (!set_policy) {
		fprintf(stderr, "Missing posix_spawnattr_setdataless_iopolicy_np\n");
		return 2;
	}

	if (setiopolicy_np(IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES, IOPOL_SCOPE_PROCESS, on) != 0)
		return 3;

	posix_spawnattr_t attributes;
	if (posix_spawnattr_init(&attributes) != 0 || set_policy(&attributes, off) != 0)
		return 4;

	char* child_argv[] = {argv[0], "--child-off", NULL};
	pid_t child;
	int error = posix_spawn(&child, argv[0], NULL, &attributes, child_argv, environ);
	if (error || !exited_successfully(child) || process_policy() != on) {
		fprintf(stderr, "forked spawn failed or changed the parent (error=%d)\n", error);
		return 5;
	}

	if (posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETEXEC) != 0)
		return 6;
	error = posix_spawn(NULL, "/nonexistent-darling-spawn-policy-test", NULL, &attributes,
		child_argv, environ);
	if (error != ENOENT || process_policy() != on) {
		fprintf(stderr, "failed replacement returned %d and left policy %d\n", error, process_policy());
		return 7;
	}

	child = fork();
	if (child == 0) {
		error = posix_spawn(NULL, argv[0], NULL, &attributes, child_argv, environ);
		fprintf(stderr, "spawn replacement returned %d\n", error);
		_exit(8);
	}
	posix_spawnattr_destroy(&attributes);
	if (!exited_successfully(child) || process_policy() != on)
		return 9;

	puts("dataless spawn and replace-in-place policies passed");
	return 0;
}
