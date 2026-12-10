// posix_spawn_file_actions_add_fileportdup2_np(): the child gets the file a fileport stands for at the
// requested descriptor. The expectations follow bsd/kern/kern_exec.c in this tree (PSFA_FILEPORT_DUP2):
//  - the file is installed at the requested descriptor and the child writes through it
//  - a target above the standard descriptors is open in the child as well, and two actions in one spawn both apply
//  - a fileport whose descriptor already has the requested number is installed there without close-on-exec
//  - the parent has no descriptor left over from the spawns
//  - a name that is not a fileport (the task port) fails the spawn with EINVAL and starts no child
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <poll.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
extern int fileport_makeport(int fd, mach_port_t *port);
extern int posix_spawn_file_actions_add_fileportdup2_np(posix_spawn_file_actions_t *, mach_port_t port, int newfd);

static int failures;

// Every descriptor of this process that is open, as one bit per number below 256; a leak anywhere in the
// range shows, not only one that lands on the lowest free number
static void open_fds(unsigned char set[32])
{
	memset(set, 0, 32);
	for (int fd = 0; fd < 256; fd++)
		if (fcntl(fd, F_GETFD) != -1)
			set[fd / 8] |= 1 << (fd % 8);
}

static int lowest_free_fd(void)
{
	int fd = dup(0);

	close(fd);
	return fd;
}

// A read that gives up: the fileport keeps a writer to the pipe alive, so a child that wrote nothing would
// otherwise leave the test waiting for ever
static ssize_t read_wait(int fd, char *buf, size_t n)
{
	struct pollfd pfd = { .fd = fd, .events = POLLIN };

	if (poll(&pfd, 1, 5000) != 1)
		return -1;
	return read(fd, buf, n);
}

#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s (errno %d)\n", msg, errno); failures++; } } while (0)

static void spawn_dup2(void)
{
	int p[2], status = 0;
	mach_port_t port = MACH_PORT_NULL;
	posix_spawn_file_actions_t fa;
	pid_t pid = 0;
	char *argv[] = { "sh", "-c", "echo through-fileport", NULL };
	char buf[64] = { 0 };
	ssize_t n;
	int rc;
	unsigned char fds_before[32], fds_after[32];

	open_fds(fds_before);

	CHECK(pipe(p) == 0, "pipe for the spawn");
	CHECK(fileport_makeport(p[1], &port) == 0, "makeport for the spawn");

	// the child's descriptor 1 is the pipe, set up by the fileport action alone
	posix_spawn_file_actions_init(&fa);
	CHECK(posix_spawn_file_actions_add_fileportdup2_np(&fa, port, STDOUT_FILENO) == 0, "add the fileport dup2 action");
	rc = posix_spawn(&pid, "/bin/sh", &fa, NULL, argv, environ);
	CHECK(rc == 0, "posix_spawn with a fileport dup2 action");
	posix_spawn_file_actions_destroy(&fa);
	close(p[1]);
	if (rc == 0) {
		n = read_wait(p[0], buf, sizeof(buf) - 1);
		CHECK(n > 0 && strncmp(buf, "through-fileport", 16) == 0, "the child's output arrives through the fileport");
		CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0, "the child exits 0");
	}
	close(p[0]);

	// a target other than 0-2: the descriptor is open in the child across exec
	{
		int q[2], keep;
		mach_port_t port2 = MACH_PORT_NULL;
		char *argv2[] = { "sh", "-c", "echo at-nine >&9", NULL };

		CHECK(pipe(q) == 0, "second pipe");
		keep = fcntl(q[1], F_DUPFD_CLOEXEC, 20);
		CHECK(keep >= 20 && fileport_makeport(keep, &port2) == 0, "makeport on a high descriptor");
		posix_spawn_file_actions_init(&fa);
		CHECK(posix_spawn_file_actions_add_fileportdup2_np(&fa, port2, 9) == 0, "add a fileport dup2 action to descriptor 9");
		rc = posix_spawn(&pid, "/bin/sh", &fa, NULL, argv2, environ);
		CHECK(rc == 0, "posix_spawn with a fileport dup2 action to descriptor 9");
		posix_spawn_file_actions_destroy(&fa);
		close(q[1]);
		close(keep);
		if (rc == 0) {
			memset(buf, 0, sizeof(buf));
			n = read_wait(q[0], buf, sizeof(buf) - 1);
			CHECK(n > 0 && strncmp(buf, "at-nine", 7) == 0, "the child writes to descriptor 9");
			CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0, "the second child exits 0");
		}
		close(q[0]);
	}

	// two fileport actions in one spawn, to different descriptors and different files
	{
		int a[2], b[2];
		mach_port_t pa = MACH_PORT_NULL, pb = MACH_PORT_NULL;
		char *argv3[] = { "sh", "-c", "echo to-out; echo to-err >&2", NULL };
		char out[64] = { 0 }, err[64] = { 0 };

		CHECK(pipe(a) == 0 && pipe(b) == 0, "pipes for two actions");
		CHECK(fileport_makeport(a[1], &pa) == 0 && fileport_makeport(b[1], &pb) == 0, "two fileports");
		posix_spawn_file_actions_init(&fa);
		posix_spawn_file_actions_add_fileportdup2_np(&fa, pa, STDOUT_FILENO);
		posix_spawn_file_actions_add_fileportdup2_np(&fa, pb, STDERR_FILENO);
		rc = posix_spawn(&pid, "/bin/sh", &fa, NULL, argv3, environ);
		CHECK(rc == 0, "posix_spawn with two fileport dup2 actions");
		posix_spawn_file_actions_destroy(&fa);
		close(a[1]);
		close(b[1]);
		if (rc == 0) {
			CHECK(read_wait(a[0], out, sizeof(out) - 1) > 0 && strncmp(out, "to-out", 6) == 0, "standard output went to the first file");
			CHECK(read_wait(b[0], err, sizeof(err) - 1) > 0 && strncmp(err, "to-err", 6) == 0, "standard error went to the second file");
			CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0, "the third child exits 0");
		}
		close(a[0]);
		close(b[0]);
	}

	// an earlier action that targets the number the fileport's descriptor was given must not destroy it. The
	// descriptor is the lowest free one when the spawn starts, so the test learns that number first.
	{
		int r[2], low;
		mach_port_t pr = MACH_PORT_NULL;
		char *argv4[] = { "sh", "-c", "echo relocated", NULL };
		char got[64] = { 0 };

		CHECK(pipe(r) == 0, "pipe for the relocation case");
		CHECK(fileport_makeport(r[1], &pr) == 0, "fileport for the relocation case");
		low = lowest_free_fd();
		posix_spawn_file_actions_init(&fa);
		posix_spawn_file_actions_addopen(&fa, low, "/dev/null", O_RDONLY, 0);
		posix_spawn_file_actions_add_fileportdup2_np(&fa, pr, STDOUT_FILENO);
		rc = posix_spawn(&pid, "/bin/sh", &fa, NULL, argv4, environ);
		CHECK(rc == 0, "posix_spawn with an open action on the number of the fileport's descriptor");
		posix_spawn_file_actions_destroy(&fa);
		close(r[1]);
		if (rc == 0) {
			CHECK(read_wait(r[0], got, sizeof(got) - 1) > 0 && strncmp(got, "relocated", 9) == 0, "the fileport's file reached the child");
			CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0, "the fourth child exits 0");
		}
		close(r[0]);
	}

	// the fileport's descriptor is created with the lowest free number; asking for exactly that number leaves
	// it in place, and it must still reach the child (dup2 clears close-on-exec, fileport_makefd sets it)
	{
		int s[2], low;
		mach_port_t ps = MACH_PORT_NULL;
		char got[64] = { 0 };

		CHECK(pipe(s) == 0, "pipe for the in-place case");
		CHECK(fileport_makeport(s[1], &ps) == 0, "fileport for the in-place case");
		low = lowest_free_fd();
		posix_spawn_file_actions_init(&fa);
		posix_spawn_file_actions_add_fileportdup2_np(&fa, ps, low);
		{
			char num[16], *argv6[] = { "sh", "-c", "echo in-place >&$0", num, NULL };

			snprintf(num, sizeof(num), "%d", low);
			rc = posix_spawn(&pid, "/bin/sh", &fa, NULL, argv6, environ);
		}
		CHECK(rc == 0, "posix_spawn with a fileport dup2 action to the number the descriptor already has");
		posix_spawn_file_actions_destroy(&fa);
		close(s[1]);
		if (rc == 0) {
			CHECK(read_wait(s[0], got, sizeof(got) - 1) > 0 && strncmp(got, "in-place", 8) == 0, "the file is open in the child at that number");
			CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0, "the fifth child exits 0");
		}
		close(s[0]);
	}

	// a name that is not a fileport: the spawn fails (EINVAL in XNU's kern_exec.c)
	posix_spawn_file_actions_init(&fa);
	CHECK(posix_spawn_file_actions_add_fileportdup2_np(&fa, mach_task_self(), 5) == 0, "add an action with the task port");
	pid = 0;
	rc = posix_spawn(&pid, "/bin/sh", &fa, NULL, argv, environ);
	CHECK(rc == EINVAL, "a fileport dup2 action with a name that is not a fileport fails the spawn with EINVAL");
	posix_spawn_file_actions_destroy(&fa);

	// every temporary descriptor the spawns made in this process has been closed again
	open_fds(fds_after);
	CHECK(memcmp(fds_before, fds_after, sizeof(fds_before)) == 0, "the parent keeps no descriptor from the fileport actions");
}

int main(void)
{
	spawn_dup2();
	if (failures == 0)
		printf("PASS posix-spawn-fileport-dup2\n");
	return failures != 0;
}
