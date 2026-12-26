// A child spawned with an explicit environment keeps the split dyld cache.
//
// Xcode's actool starts AssetCatalogAgent-AssetRuntime with only DYLD_PRINT_BAD_ROOTS,
// DYLD_FRAMEWORK_PATH and DYLD_LIBRARY_PATH. Darling maps the dyld shared cache only when
// DYLD_SHARED_CACHE_SPLIT_DIR is set, so that child mapped no cache and failed with
// "Library not loaded: .../FontServices.framework/libFontParser.dylib ... image not found"
// (darlinghq/darling#3604). sys_execve now forwards DYLD_SHARED_CACHE_SPLIT_DIR and
// DYLD_SHARED_CACHE_SPLIT_POLICY from the caller when the new environment has no entry for them.
//
// The parent spawns itself as a child, always with DYLD_PRINT_BAD_ROOTS, DYLD_FRAMEWORK_PATH and
// DYLD_LIBRARY_PATH (the parent's values, so the library's dependencies resolve; bogus ones if unset):
//   A: nothing else                                                 -> parent's SPLIT_DIR and SPLIT_POLICY forwarded
//   B: the parent's SPLIT_DIR and SPLIT_POLICY (control)            -> unchanged, no second entry
//   C: SPLIT_DIR=<parent's dir>/. (same directory, other spelling)  -> kept as given, no second entry; policy forwarded
//   D: SPLIT_DIR=/nonexistent-dir                                   -> kept, dyld cannot map a cache and aborts
// The parent passes the values the child must see on its command line. The child checks that getenv() returns
// exactly those and that its environment holds one entry per key (a fix that appends the parent's value even
// when the child has its own would leave two), then dlopen()s a library that exists only in the cache. A load
// error other than "image not found" counts as mapped: a dependency may be missing in the session's overlays,
// which this test is not about.
// Run from a Darling session that uses a split cache (DYLD_SHARED_CACHE_SPLIT_DIR set).
//
// Build inside Darling or cross-compile against the SDK:
//   clang -o spawn-cache-env darling/tests/spawn-cache-env.c
// Exits 0 on success, non-zero on failure.

#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define CACHE_ONLY_LIB "/System/Library/PrivateFrameworks/FontServices.framework/libFontParser.dylib"
#define DIR_KEY "DYLD_SHARED_CACHE_SPLIT_DIR"
#define POLICY_KEY "DYLD_SHARED_CACHE_SPLIT_POLICY"
#define UNSET "-"

extern char **environ;

enum {
	CHILD_LOAD_ERROR = 1,	// cache mapped, a dependency is missing
	CHILD_NO_IMAGE = 3,	// no cache: "image not found"
	CHILD_DIR_ENTRIES = 20,
	CHILD_POLICY_ENTRIES = 21,
	CHILD_DIR_VALUE = 22,
	CHILD_POLICY_VALUE = 23,
};

static int count_entries(const char *key)
{
	size_t n = strlen(key);
	int count = 0;
	for (char **e = environ; *e; e++)
		if (strncmp(*e, key, n) == 0 && (*e)[n] == '=')
			count++;
	return count;
}

static int same_value(const char *actual, const char *expected)
{
	return strcmp(expected, UNSET) == 0 ? actual == NULL : actual && strcmp(actual, expected) == 0;
}

static int child(const char *expect_dir, const char *expect_policy)
{
	const char *dir = getenv(DIR_KEY);
	const char *policy = getenv(POLICY_KEY);
	printf("CHILD SPLIT_DIR=%s SPLIT_POLICY=%s entries=%d/%d\n", dir ? dir : "(unset)", policy ? policy : "(unset)",
		count_entries(DIR_KEY), count_entries(POLICY_KEY));
	if (count_entries(DIR_KEY) != 1)
		return CHILD_DIR_ENTRIES;
	if (strcmp(expect_policy, UNSET) != 0 && count_entries(POLICY_KEY) != 1)
		return CHILD_POLICY_ENTRIES;
	if (!same_value(dir, expect_dir))
		return CHILD_DIR_VALUE;
	if (!same_value(policy, expect_policy))
		return CHILD_POLICY_VALUE;

	void *handle = dlopen(CACHE_ONLY_LIB, RTLD_NOW);
	if (handle)
		return 0;
	const char *err = dlerror();
	printf("CHILD dlopen: %s\n", err);
	return strstr(err, "image not found") ? CHILD_NO_IMAGE : CHILD_LOAD_ERROR;
}

// Spawns self as the child with the always-present variables plus the given SPLIT_* entries (NULL: absent).
static int run_child(const char *self, const char *label, const char *env_dir, const char *env_policy,
	const char *expect_dir, const char *expect_policy)
{
	char fw_entry[8192], lib_entry[8192], dir_entry[4096], policy_entry[4096];
	char *env[7];
	int n = 0;
	const char *fw = getenv("DYLD_FRAMEWORK_PATH");
	const char *lib = getenv("DYLD_LIBRARY_PATH");
	snprintf(fw_entry, sizeof(fw_entry), "DYLD_FRAMEWORK_PATH=%s", fw ? fw : "/nonexistent-frameworks");
	snprintf(lib_entry, sizeof(lib_entry), "DYLD_LIBRARY_PATH=%s", lib ? lib : "/nonexistent-lib");
	env[n++] = "DYLD_PRINT_BAD_ROOTS=none";
	env[n++] = fw_entry;
	env[n++] = lib_entry;
	if (env_dir) {
		snprintf(dir_entry, sizeof(dir_entry), DIR_KEY "=%s", env_dir);
		env[n++] = dir_entry;
	}
	if (env_policy) {
		snprintf(policy_entry, sizeof(policy_entry), POLICY_KEY "=%s", env_policy);
		env[n++] = policy_entry;
	}
	env[n] = NULL;

	int out[2];
	if (pipe(out) != 0) {
		perror("pipe");
		return -1;
	}
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, out[1], 1);
	posix_spawn_file_actions_adddup2(&actions, out[1], 2);
	posix_spawn_file_actions_addclose(&actions, out[0]);
	posix_spawn_file_actions_addclose(&actions, out[1]);
	char *argv[] = { (char *)self, "child", (char *)expect_dir, (char *)expect_policy, NULL };
	pid_t pid;
	int err = posix_spawn(&pid, self, &actions, NULL, argv, env);
	posix_spawn_file_actions_destroy(&actions);
	close(out[1]);
	if (err != 0) {
		fprintf(stderr, "posix_spawn: %s\n", strerror(err));
		close(out[0]);
		return -1;
	}
	char buf[4096];
	size_t len = 0;
	ssize_t r;
	while (len < sizeof(buf) - 1 && (r = read(out[0], buf + len, sizeof(buf) - 1 - len)) > 0)
		len += r;
	buf[len] = '\0';
	close(out[0]);
	int status;
	waitpid(pid, &status, 0);
	int rc = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
	printf("%s: rc=%d\n%s%s", label, rc, buf, len && buf[len - 1] == '\n' ? "" : "\n");
	return rc;
}

static int cache_mapped(int rc)
{
	return rc == 0 || rc == CHILD_LOAD_ERROR;
}

int main(int argc, char **argv)
{
	if (argc == 4 && strcmp(argv[1], "child") == 0)
		return child(argv[2], argv[3]);

	const char *dir = getenv(DIR_KEY);
	const char *policy = getenv(POLICY_KEY);
	if (!dir || !dir[0]) {
		fprintf(stderr, "FAIL: " DIR_KEY " is not set in this session\n");
		return 2;
	}
	char self[4096], dir_dot[4096];
	uint32_t size = sizeof(self);
	if (_NSGetExecutablePath(self, &size) != 0) {
		fprintf(stderr, "FAIL: _NSGetExecutablePath\n");
		return 2;
	}
	snprintf(dir_dot, sizeof(dir_dot), "%s/.", dir);
	const char *want_policy = policy ? policy : UNSET;

	int a = run_child(self, "A (no SPLIT_* in the child's environment)", NULL, NULL, dir, want_policy);
	int b = run_child(self, "B (the parent's SPLIT_*)", dir, policy, dir, want_policy);
	int c = run_child(self, "C (SPLIT_DIR=<dir>/.)", dir_dot, NULL, dir_dot, want_policy);
	int d = run_child(self, "D (SPLIT_DIR=/nonexistent-dir)", "/nonexistent-dir", NULL, "/nonexistent-dir", want_policy);

	int failures = 0;
	if (!cache_mapped(a)) { fprintf(stderr, "FAIL: A: SPLIT_* not forwarded (rc %d)\n", a); failures++; }
	if (!cache_mapped(b)) { fprintf(stderr, "FAIL: B: control child failed (rc %d)\n", b); failures++; }
	if (!cache_mapped(c)) { fprintf(stderr, "FAIL: C: explicit SPLIT_DIR not kept as given (rc %d)\n", c); failures++; }
	if (d < 128) { fprintf(stderr, "FAIL: D: an explicit SPLIT_DIR was replaced (rc %d)\n", d); failures++; }
	if (failures == 0)
		printf("PASS: spawn-cache-env\n");
	return failures ? 1 : 0;
}
