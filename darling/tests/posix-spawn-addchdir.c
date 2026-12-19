// posix_spawn_file_actions_addchdir() and posix_spawn_file_actions_addfchdir(), the macOS 16.0 names of the
// _np variants (libsyscall/wrappers/spawn/posix_spawn.c in xnu-12377.121.6). Discord's Electron weak-imports
// addchdir; with the symbol missing the import binds to 0 and the app crashes at start. Each spawned child
// is /bin/pwd with its stdout on a pipe; the parent compares the printed directory with the one requested,
// and checks the parent's own cwd is unchanged and the error returns match the _np variants.
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
int posix_spawn_file_actions_addchdir(posix_spawn_file_actions_t *, const char *);
int posix_spawn_file_actions_addfchdir(posix_spawn_file_actions_t *, int);
int posix_spawn_file_actions_addchdir_np(posix_spawn_file_actions_t *, const char *);
int posix_spawn_file_actions_addfchdir_np(posix_spawn_file_actions_t *, int);

static int failures;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL line %d: %s (errno %d)\n", __LINE__, msg, errno); failures++; } } while (0)

// Runs /bin/pwd -P under fa and returns what it printed (without the newline) in out
static int run_pwd(posix_spawn_file_actions_t *fa, char *out, size_t n)
{
	int p[2], status = 0;
	pid_t pid = 0;
	char *argv[] = { "pwd", "-P", NULL };
	ssize_t got;

	out[0] = '\0';
	if (pipe(p) != 0 || posix_spawn_file_actions_adddup2(fa, p[1], 1) != 0)
		return -1;
	if (posix_spawn(&pid, "/bin/pwd", fa, NULL, argv, environ) != 0) {
		close(p[0]);
		close(p[1]);
		return -1;
	}
	close(p[1]);
	got = read(p[0], out, n - 1);
	close(p[0]);
	if (got < 0)
		got = 0;
	out[got] = '\0';
	if (got > 0 && out[got - 1] == '\n')
		out[got - 1] = '\0';
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return -1;
	return 0;
}

int main(void)
{
	char tmpl[] = "/tmp/posix-spawn-addchdir.XXXXXX";
	char want[PATH_MAX], got[PATH_MAX], before[PATH_MAX], after[PATH_MAX];
	posix_spawn_file_actions_t fa;
	int fd;

	if (!mkdtemp(tmpl) || !realpath(tmpl, want)) {
		printf("FAIL: cannot make the test directory (errno %d)\n", errno);
		return 1;
	}
	getcwd(before, sizeof before);
	CHECK(strcmp(before, want) != 0, "the test directory must differ from the parent's cwd");

	CHECK(posix_spawn_file_actions_init(&fa) == 0, "init");
	CHECK(posix_spawn_file_actions_addchdir(&fa, tmpl) == 0, "addchdir");
	CHECK(run_pwd(&fa, got, sizeof got) == 0, "spawn with addchdir");
	CHECK(strcmp(got, want) == 0, "addchdir: the child's cwd is the requested directory");
	if (strcmp(got, want) != 0)
		printf("  addchdir: child printed '%s', want '%s'\n", got, want);
	posix_spawn_file_actions_destroy(&fa);

	fd = open(tmpl, O_RDONLY | O_DIRECTORY);
	CHECK(fd >= 0, "open the test directory");
	CHECK(posix_spawn_file_actions_init(&fa) == 0, "init");
	CHECK(posix_spawn_file_actions_addfchdir(&fa, fd) == 0, "addfchdir");
	CHECK(run_pwd(&fa, got, sizeof got) == 0, "spawn with addfchdir");
	CHECK(strcmp(got, want) == 0, "addfchdir: the child's cwd is the requested directory");
	if (strcmp(got, want) != 0)
		printf("  addfchdir: child printed '%s', want '%s'\n", got, want);
	posix_spawn_file_actions_destroy(&fa);
	close(fd);

	// The _np names must forward to the same actions
	CHECK(posix_spawn_file_actions_init(&fa) == 0, "init");
	CHECK(posix_spawn_file_actions_addchdir_np(&fa, tmpl) == 0, "addchdir_np");
	CHECK(run_pwd(&fa, got, sizeof got) == 0, "spawn with addchdir_np");
	CHECK(strcmp(got, want) == 0, "addchdir_np: the child's cwd is the requested directory");
	posix_spawn_file_actions_destroy(&fa);

	fd = open(tmpl, O_RDONLY | O_DIRECTORY);
	CHECK(fd >= 0, "open the test directory");
	CHECK(posix_spawn_file_actions_init(&fa) == 0, "init");
	CHECK(posix_spawn_file_actions_addfchdir_np(&fa, fd) == 0, "addfchdir_np");
	CHECK(run_pwd(&fa, got, sizeof got) == 0, "spawn with addfchdir_np");
	CHECK(strcmp(got, want) == 0, "addfchdir_np: the child's cwd is the requested directory");
	posix_spawn_file_actions_destroy(&fa);
	close(fd);

	getcwd(after, sizeof after);
	CHECK(strcmp(before, after) == 0, "the parent's cwd is unchanged");

	// Error returns, as for the _np variants
	char longpath[PATH_MAX + 1];
	memset(longpath, 'a', PATH_MAX);
	longpath[PATH_MAX] = '\0';
	CHECK(posix_spawn_file_actions_init(&fa) == 0, "init");
	CHECK(posix_spawn_file_actions_addchdir(NULL, "/") == EINVAL, "addchdir(NULL) is EINVAL");
	CHECK(posix_spawn_file_actions_addchdir(&fa, longpath) == ENAMETOOLONG, "addchdir(too long) is ENAMETOOLONG");
	CHECK(posix_spawn_file_actions_addfchdir(NULL, 0) == EINVAL, "addfchdir(NULL) is EINVAL");
	CHECK(posix_spawn_file_actions_addfchdir(&fa, -1) == EBADF, "addfchdir(-1) is EBADF");
	posix_spawn_file_actions_destroy(&fa);

	rmdir(tmpl);
	if (failures) {
		printf("FAILED: %d check(s)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
