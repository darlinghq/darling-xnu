// File permissions follow the process's user: user 0 reads and writes whatever the modes say, any other user only
// what they allow, also after fork, in a new thread, after posix_spawn and after exec. Darling started by a setuid
// launcher or without namespaces never gives user 0 that override, which the test reports and skips.
// Also: a thread identity that is given up, an execute-only program, O_SEARCH on a folder without execute bits, a
// resource fork, a case-insensitive lookup in a search-only folder (so on such a volume) and the child of an old thread.
// Valid on macOS when run as root.
//
// Build with the Darwin SDK:
//   clang -Wall -Wextra -o permissions-by-uid darling/tests/permissions-by-uid.c
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/kauth.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

static const char* const FILES[] = { "ro", "none", "rw" };
static const mode_t MODES[] = { 0444, 0000, 0644 };

static int failures;
// whether user 0 can get the override at all, see override_permitted()
static int permitted = 1;

static void expect(const char* context, const char* what, int result, int error)
{
	int got = result < 0 ? errno : 0;

	if (got != error) {
		printf("FAIL %s, uid %d: %s: error %d, expected %d\n", context, (int) geteuid(), what, got, error);
		failures++;
	}
	if (result > 0)
		close(result);
}

// access() must agree with open(). It asks for the real user, so it can only be compared where that is the
// effective one, as it always is in Darling.
static void expect_access(const char* context, const char* path, int mode, int error)
{
	expect(context, path, faccessat(AT_FDCWD, path, mode, AT_EACCESS), error);
	if (getuid() == geteuid())
		expect(context, path, access(path, mode), error);
}

// Runs in the directory the files are in
static int check(const char* context, int overrides)
{
	const int refused = overrides ? 0 : EACCES;
	const int before = failures;

	expect(context, "write a 0444 file", open("ro", O_WRONLY), refused);
	expect_access(context, "ro", W_OK, refused);
	expect(context, "read a 0000 file", open("none", O_RDONLY), refused);
	expect_access(context, "none", R_OK, refused);
	expect(context, "create in a 0555 folder", open("locked/new", O_WRONLY | O_CREAT, 0600), refused);
	unlink("locked/new");
	expect(context, "write a 0644 file", open("rw", O_WRONLY), 0);
	expect_access(context, "rw", W_OK, 0);
	expect(context, "search a 0600 folder", open("closed", O_SEARCH | O_DIRECTORY), refused);
	expect(context, "write a 0444 file's resource fork", open("ro/..namedfork/rsrc", O_WRONLY | O_CREAT, 0600), refused);
	// Darling reads the folder to find the name, which for another user takes the override
	if (permitted)
		expect(context, "find a name in another case in a 0111 folder", open("searchonly/NAME", O_RDONLY), 0);
	return failures != before;
}

struct thread_check {
	int overrides, failed;
};

static void* check_thread(void* argument)
{
	struct thread_check* c = argument;

	c->failed = check("new thread", c->overrides);
	return NULL;
}

static void wait_for(const char* context, pid_t child)
{
	int status = 0;

	if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("FAIL %s, uid %d\n", context, (int) geteuid());
		failures++;
	}
}

static void check_everywhere(const char* self, int overrides)
{
	const char* expected = overrides ? "1" : "0";
	struct thread_check c = { overrides, 1 };
	pthread_t thread;
	pid_t child;

	check("this process", overrides);

	fflush(stdout);
	child = fork();
	if (child == 0) {
		int failed = check("fork child", overrides);

		fflush(stdout);
		_exit(failed);
	}
	wait_for("fork child", child);

	if (pthread_create(&thread, NULL, check_thread, &c) != 0 || pthread_join(thread, NULL) != 0 || c.failed) {
		printf("FAIL new thread, uid %d\n", (int) geteuid());
		failures++;
	}

	char* const spawn_argv[] = { (char*) self, "posix_spawn", (char*) expected, NULL };
	if (posix_spawn(&child, self, NULL, NULL, spawn_argv, environ) != 0)
		child = -1;
	wait_for("posix_spawn", child);

	fflush(stdout);
	child = fork();
	if (child == 0) {
		execl(self, self, "exec", expected, (char*) NULL);
		_exit(127);
	}
	wait_for("exec", child);
}

// The kernel's rule for a program without read permission: it runs, and its own user cannot read it
static void check_execute_only(void)
{
	pid_t child = -1;
	char* const spawn_argv[] = { "./xonly", "run", NULL };

	expect("execute-only", "read it", open("xonly", O_RDONLY), EACCES);
	if (posix_spawn(&child, "./xonly", NULL, NULL, spawn_argv, environ) != 0)
		child = -1;
	wait_for("execute-only, posix_spawn", child);

	fflush(stdout);
	child = fork();
	if (child == 0) {
		execl("./xonly", "./xonly", "run", (char*) NULL);
		_exit(127);
	}
	wait_for("execute-only, exec", child);
	expect("execute-only", "read it after running it", open("xonly", O_RDONLY), EACCES);
}

// A thread takes another identity and gives it up again, as notifyd does for each file it watches
static void check_thread_identity(uid_t user)
{
	if (pthread_setugid_np(user, getegid()) != 0) {
		printf("FAIL pthread_setugid_np: error %d\n", errno);
		failures++;
		return;
	}
	check("thread identity", 0);
	if (pthread_setugid_np(KAUTH_UID_NONE, KAUTH_GID_NONE) != 0 || getuid() != 0 || geteuid() != 0) {
		printf("FAIL identity given up: uid %d, euid %d, expected 0\n", (int) getuid(), (int) geteuid());
		failures++;
	}
	check("identity given up", 1);
}

static int to_thread[2];

// A thread that exists while the process is user 501 keeps that state; its child must not
static void* fork_later(void* argument)
{
	char byte;
	pid_t child;

	if (read(to_thread[0], &byte, 1) != 1)
		return argument;
	fflush(stdout);
	child = fork();
	if (child == 0) {
		int failed = check("child of an older thread", 1);

		fflush(stdout);
		_exit(failed);
	}
	wait_for("child of an older thread", child);
	return argument;
}

static int copy_executable(const char* from, const char* to, uid_t owner)
{
	int in = open(from, O_RDONLY), out = open(to, O_WRONLY | O_CREAT | O_EXCL, 0700);
	char buffer[65536];
	ssize_t length = -1;

	while (in >= 0 && out >= 0 && (length = read(in, buffer, sizeof(buffer))) > 0) {
		if (write(out, buffer, length) != length)
			length = -1;
	}
	if (length == 0 && (fchown(out, owner, -1) != 0 || fchmod(out, 0111) != 0))
		length = -1;
	close(in);
	close(out);
	return (int) length;
}

// Whether user 0 can get the override at all: Linux says so in the permitted set, which only Darling shows here
static int override_permitted(void)
{
	FILE* status = fopen("/proc/self/status", "r");
	unsigned long long permitted;
	char line[256];
	int result = 1;

	if (status == NULL)
		status = fopen("/Volumes/SystemRoot/proc/self/status", "r");
	if (status == NULL)
		return result;
	while (fgets(line, sizeof(line), status) != NULL) {
		if (sscanf(line, "CapPrm: %llx", &permitted) == 1)
			result = (permitted >> 1) & 1; // CAP_DAC_OVERRIDE
	}
	fclose(status);
	return result;
}

int main(int argc, char** argv)
{
	char directory[] = "/tmp/permissions-by-uid.XXXXXX";
	char self[4096];

	int skipped = 0;

	// the execute-only copy
	if (argc == 2)
		return 0;

	permitted = override_permitted();
	// the program started again by itself, already in the directory
	if (argc == 3)
		return check(argv[1], argv[2][0] == '1');

	if (realpath(argv[0], self) == NULL || mkdtemp(directory) == NULL || chdir(directory) != 0) {
		perror("prepare");
		return 1;
	}

	const uid_t initial = geteuid();
	const uid_t user = initial != 0 ? initial : 501;
	for (size_t i = 0; i < sizeof(FILES) / sizeof(FILES[0]); i++) {
		int fd = open(FILES[i], O_WRONLY | O_CREAT | O_EXCL, 0600);

		if (fd < 0 || fchown(fd, user, -1) != 0 || fchmod(fd, MODES[i]) != 0) {
			perror(FILES[i]);
			return 1;
		}
		close(fd);
	}
	if (mkdir("locked", 0700) != 0 || chown("locked", user, -1) != 0 || chmod("locked", 0555) != 0 ||
	    mkdir("closed", 0700) != 0 || chown("closed", user, -1) != 0 || chmod("closed", 0600) != 0 ||
	    mkdir("searchonly", 0700) != 0 || close(open("searchonly/name", O_WRONLY | O_CREAT, 0644)) != 0 ||
	    chown("searchonly/name", user, -1) != 0 || chown("searchonly", user, -1) != 0 ||
	    chmod("searchonly", 0111) != 0 || chown(".", user, -1) != 0 || copy_executable(self, "xonly", user) != 0) {
		perror("locked");
		return 1;
	}
	if (initial == 0 && seteuid(user) != 0) {
		perror("seteuid");
		return 1;
	}
	check_everywhere(self, 0);
	// only with the override can Darling open a file that the user may execute and not read
	if (permitted)
		check_execute_only();

	pthread_t older;
	const int have_older = pipe(to_thread) == 0 && pthread_create(&older, NULL, fork_later, NULL) == 0;

	if (seteuid(0) != 0) {
		printf("SKIP user 0: seteuid(0) is not allowed\n");
		skipped = 1;
	} else {
		if (permitted) {
			check_everywhere(self, 1);
			if (!have_older || write(to_thread[1], "", 1) != 1 || pthread_join(older, NULL) != 0) {
				printf("FAIL older thread\n");
				failures++;
			}
			check_thread_identity(user);
		} else {
			printf("SKIP user 0: no file permission override here (setuid or nonroot mode)\n");
			skipped = 1;
		}
		if (seteuid(user) != 0) {
			perror("seteuid");
			return 1;
		}
		check_everywhere(self, 0);
		if (initial == 0 && seteuid(0) != 0)
			perror("seteuid");
	}

	chmod("locked", 0700);
	unlink("locked/new");
	rmdir("locked");
	chmod("closed", 0700);
	rmdir("closed");
	unlink("xonly");
	chmod("searchonly", 0700);
	unlink("searchonly/name");
	rmdir("searchonly");
	for (size_t i = 0; i < sizeof(FILES) / sizeof(FILES[0]); i++)
		unlink(FILES[i]);
	if (chdir("/") == 0)
		rmdir(directory);

	if (!failures)
		puts(skipped ? "SKIP: user 0 part not run; other users are held to the modes"
		             : "PASS: file permissions follow the user of the process");
	// 77: ctest reports the test as skipped
	return failures ? 1 : skipped ? 77 : 0;
}
