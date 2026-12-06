// posix_spawn() attributes and file actions, checked from inside the child:
//  - POSIX_SPAWN_SETSIGDEF resets the signals of the set to SIG_DFL in the child
//    (posix_spawnattr_setsigdefault(3)): a SIGCHLD the parent ignores is then not ignored in the child
//  - POSIX_SPAWN_SETSID makes the child the leader of a new session
//  - a file action that opens a file leaves the child with that descriptor only, not with the
//    descriptor open() chose first
//  - a fileport dup2 action, which this layer cannot carry out, fails the spawn
// The expectations follow the posix_spawn(2) and posix_spawnattr_setflags(3) manual pages. The program
// is its own child: "posix-spawn-attributes MODE" runs one probe and reports on standard output.
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
extern int posix_spawn_file_actions_add_fileportdup2_np(posix_spawn_file_actions_t *, unsigned int port, int newfd);

#define MAXFD 256

static int failures;

#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } } while (0)

static void list_fds(char *out, size_t n)
{
	size_t len = 0;

	out[0] = 0;
	for (int fd = 0; fd < MAXFD; fd++) {
		if (fcntl(fd, F_GETFD) >= 0)
			len += snprintf(out + len, n - len, "%d ", fd);
	}
}

static int in_list(const char *list, int fd)
{
	char pat[20], padded[2100];

	snprintf(pat, sizeof(pat), " %d ", fd);
	snprintf(padded, sizeof(padded), " %s", list);
	return strstr(padded, pat) != NULL;
}

// The first descriptor of CHILD (a "n n n " list) that is neither in PARENT nor ALLOWED, or -1
static int first_extra(const char *child, const char *parent, int allowed)
{
	int fd, n;

	while (sscanf(child, "%d%n", &fd, &n) == 1) {
		if (fd != allowed && !in_list(parent, fd))
			return fd;
		child += n;
	}
	return -1;
}

static int child_main(const char *mode, const char *arg)
{
	if (strcmp(mode, "sigchld") == 0) {
		// "reaped": SIGCHLD is not ignored here, wait returns the child
		pid_t g = fork();
		if (g == 0)
			_exit(0);
		int st;
		pid_t r = waitpid(-1, &st, 0);
		printf("%s\n", r == g ? "reaped" : (r < 0 && errno == ECHILD) ? "echild" : "other");
	} else if (strcmp(mode, "session") == 0) {
		printf("sid=%d pid=%d pgrp=%d\n", (int)getsid(0), (int)getpid(), (int)getpgrp());
	} else if (strcmp(mode, "fds") == 0) {
		char buf[2048];
		list_fds(buf, sizeof(buf));
		printf("%s\n", buf);
	} else {
		printf("unknown mode\n");
		return 2;
	}
	return 0;
}

// Runs the probe MODE in a child spawned with ATTR (may be NULL) and the file actions EXTRA already added (may be
// NULL; run() adds its own after them and destroys the object). The child's standard output is a pipe the parent
// reads. Returns the wait status; OUT gets what the child printed.
static int run(char *self, const char *mode, const char *arg, const posix_spawnattr_t *attr, posix_spawn_file_actions_t *extra,
		char *out, size_t n)
{
	int p[2];
	posix_spawn_file_actions_t fa;
	pid_t pid;
	char *args[] = { self, "child", (char *)mode, (char *)arg, NULL };

	out[0] = 0;
	if (pipe(p) != 0) {
		printf("FAIL: pipe\n");
		exit(1);
	}
	if (extra)
		fa = *extra;
	else
		posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_adddup2(&fa, p[1], 1);
	posix_spawn_file_actions_addclose(&fa, p[0]);
	posix_spawn_file_actions_addclose(&fa, p[1]);
	int rc = posix_spawn(&pid, self, &fa, attr, args, environ);
	posix_spawn_file_actions_destroy(&fa);
	close(p[1]);
	if (rc != 0) {
		printf("FAIL: posix_spawn(%s): %s\n", mode, strerror(rc));
		failures++;
		close(p[0]);
		return -1;
	}
	size_t len = 0;
	ssize_t r;
	while (len < n - 1 && (r = read(p[0], out + len, n - 1 - len)) > 0)
		len += r;
	out[len] = 0;
	close(p[0]);
	if (len && out[len - 1] == '\n')
		out[len - 1] = 0;
	int st = 0;
	waitpid(pid, &st, 0);
	return st;
}

static int exited_ok(int st)
{
	return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	if (argc > 2 && strcmp(argv[1], "child") == 0)
		return child_main(argv[2], argc > 3 && argv[3] ? argv[3] : "");

	char out[2048];
	int st;
	posix_spawnattr_t attr;

	// the parent ignores SIGCHLD, a disposition that is a kernel ignore in the child as well, unlike the others
	// Darling emulates
	signal(SIGCHLD, SIG_IGN);

	// SETSIGDEF with SIGCHLD in the set: the child can wait for its children. (This also holds on macOS without the
	// flag, where an inherited SIGCHLD ignore does not reap; under Darling the ignore is a kernel ignore and does.)
	sigset_t def;
	sigemptyset(&def);
	sigaddset(&def, SIGCHLD);
	posix_spawnattr_init(&attr);
	posix_spawnattr_setsigdefault(&attr, &def);
	posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF);
	st = run(argv[0], "sigchld", "", &attr, NULL, out, sizeof(out));
	// (the parent's own wait for the child may find it already reaped, so only what the child printed counts)
	CHECK(strcmp(out, "reaped") == 0, "SETSIGDEF resets SIGCHLD: the child can wait for its child");
	if (strcmp(out, "reaped") != 0)
		printf("  status 0x%x, child printed \"%s\"\n", st, out);
	posix_spawnattr_destroy(&attr);
	signal(SIGCHLD, SIG_DFL);

	// SETSID
	char want[128];
	st = run(argv[0], "session", "", NULL, NULL, out, sizeof(out));
	snprintf(want, sizeof(want), "sid=%d ", (int)getsid(0));
	CHECK(exited_ok(st) && strncmp(out, want, strlen(want)) == 0, "without SETSID the child stays in the parent's session");
	posix_spawnattr_init(&attr);
	posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
	st = run(argv[0], "session", "", &attr, NULL, out, sizeof(out));
	int sid = -1, cpid = -1, pgrp = -1;
	CHECK(exited_ok(st) && sscanf(out, "sid=%d pid=%d pgrp=%d", &sid, &cpid, &pgrp) == 3, "the session probe reports");
	CHECK(sid == cpid && sid != (int)getsid(0), "SETSID: the child is the leader of a new session");
	CHECK(pgrp == cpid, "SETSID: the child leads its own process group");
	posix_spawnattr_destroy(&attr);

	// OPEN: the child has the requested descriptor and no other new one
	posix_spawn_file_actions_t fa;
	char *self = argv[0];
	char parent_fds[2048];
	list_fds(parent_fds, sizeof(parent_fds));
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_addopen(&fa, 20, "/dev/null", O_RDWR, 0);
	st = run(self, "fds", "", NULL, &fa, out, sizeof(out));
	// the child has 20, and no descriptor the parent did not have (the descriptor open() picked would be one;
	// the pipe run() makes is closed in the child again)
	CHECK(exited_ok(st), "the descriptor probe ran");
	CHECK(in_list(out, 20), "OPEN: the child has descriptor 20");
	int extra = first_extra(out, parent_fds, 20);
	CHECK(extra == -1, "OPEN leaves no descriptor in the child that the parent did not have");
	if (extra != -1)
		printf("  child has: %s\n  parent had: %s\n", out, parent_fds);

	// FILEPORT_DUP2 with a port that names no file: the spawn must fail and must not start a child that quietly
	// lacks the descriptor
	posix_spawn_file_actions_t fp;
	posix_spawn_file_actions_init(&fp);
	posix_spawn_file_actions_add_fileportdup2_np(&fp, 0x7ff1, 22);
	pid_t pid;
	char *cargs[] = { self, "child", "fds", NULL };
	int rc = posix_spawn(&pid, self, &fp, NULL, cargs, environ);
	CHECK(rc != 0, "a FILEPORT_DUP2 action that cannot be carried out fails the spawn");
	if (rc == 0)
		waitpid(pid, &st, 0);
	posix_spawn_file_actions_destroy(&fp);

	if (failures == 0)
		printf("PASS: posix_spawn SETSIGDEF, SETSID and file actions\n");
	return failures ? 1 : 0;
}
