// Linux host regression: run with darling/tests/run-posix-spawn-reap-host.sh.
// The runner cuts out of posix_spawn.c what the parent does with the exec pipe; it runs here with a real child and a
// real pipe. As in XNU (bsd/kern/kern_exec.c), a failed spawn leaves no child behind and *pid holds that child's pid.
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

static int interrupts_read, interrupts_wait, read_error;

// The emulation's system calls return a negative errno
static long sys_read_nocancel(int fd, void* buffer, unsigned long size)
{
	if (interrupts_read-- > 0)
		return -EINTR;
	if (read_error)
		return -read_error;
	long ret = read(fd, buffer, size);
	return ret < 0 ? -errno : ret;
}

static long sys_wait4_nocancel(int pid, int* status, int options, void* rusage)
{
	(void)rusage;
	if (interrupts_wait-- > 0)
		return -EINTR;
	long ret = waitpid(pid, status, options);
	return ret < 0 ? -errno : ret;
}

#define close_internal close
static void wait_for_exec_checkin(int pid, int32_t forked_version) { (void)pid; (void)forked_version; }

#include SPAWN_RECORD_INC

static int parent(int* pid, int my_pid, int read_end, uint64_t ports_ticket)
{
	int pipe[2] = { read_end, -1 };
	int ret;
	(void)ports_ticket;

	*pid = my_pid;
#include SPAWN_PARENT_INC
	return ret;
}

// What the child does: writes the version record, then an error record and exit(127) (error), or closes the pipe as
// execve() does and runs on (running), or dies
enum child { fails, running, killed };

static int failures;

// a parent that waits for a child which runs on never returns
static void stuck(int signal)
{
	(void)signal;
	static const char message[] = "FAIL: the parent waits for a child that runs on\n";
	if (write(1, message, sizeof(message) - 1) < 0)
		_exit(2);
	_exit(1);
}

static void run(const char* name, enum child child, uint64_t ports_ticket, int broken_read)
{
	int fds[2], hold[2], ready[2], pid = 0;
	char byte = 0;
	if (pipe(fds) || pipe(hold) || pipe(ready))
		_exit(2);
	pid_t my_pid = fork();
	if (my_pid < 0)
		_exit(2);
	if (my_pid == 0) {
		struct spawn_record record = { spawn_record_version, 1 };
		close(fds[0]);
		close(hold[1]);
		if (write(fds[1], &record, sizeof(record)) != sizeof(record) || write(ready[1], &byte, 1) != 1)
			_exit(2);
		if (child == killed)
			raise(SIGKILL);
		if (child == fails) {
			record = (struct spawn_record){ spawn_record_error, -ENOENT };
			if (write(fds[1], &record, sizeof(record)) != sizeof(record))
				_exit(2);
			_exit(127);
		}
		close(fds[1]);
		_exit(read(hold[0], &byte, 1) != 0);
	}
	close(fds[1]);
	close(hold[0]);
	close(ready[1]);
	// the version record is in the pipe before the parent reads or closes it
	if (read(ready[0], &byte, 1) != 1)
		_exit(2);
	close(ready[0]);
	interrupts_read = interrupts_wait = 1;
	read_error = broken_read;

	// a parent that waits for a child which runs on is stopped here
	signal(SIGALRM, stuck);
	alarm(10);
	int ret = parent(&pid, my_pid, fds[0], ports_ticket);
	alarm(0);
	int want = broken_read ? -broken_read : child == fails ? -ENOENT : 0;
	int left = waitpid(-1, NULL, WNOHANG);
	int reaped = left == -1 && errno == ECHILD;
	int passed = ret == want && pid == my_pid && reaped == (child == fails);
	printf("%s: %s (returned %d, pid %s, child %s)\n", passed ? "PASS" : "FAIL", name, ret,
		pid == my_pid ? "kept" : "changed", reaped ? "reaped" : "left");
	failures += !passed;

	close(hold[1]);
	if (!reaped)
		waitpid(my_pid, NULL, 0);
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	run("failed spawn", fails, 0, 0);
	run("failed spawn with port actions", fails, 1, 0);
	run("started child is not waited for", running, 0, 0);
	run("started child with port actions", running, 1, 0);
	run("failed read of the pipe does not wait", running, 1, EBADF);
	run("child killed before execve is left to the caller", killed, 0, 0);
	return failures != 0;
}
