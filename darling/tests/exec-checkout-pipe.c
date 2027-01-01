// Linux host regression: run with darling/tests/run-exec-checkout-pipe.sh.
// The runner includes the actual execve.c helper and pipe setup through checkout.
// Inspecting only after exec would miss the bug: the pipe already had CLOEXEC.
//
// Real pipe2/fcntl/close operations; duplication and checkout errors are injected.
// Contracts: https://man7.org/linux/man-pages/man2/pipe.2.html
//            https://man7.org/linux/man-pages/man2/F_DUPFD.2const.html
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/conversion/fcntl/fcntl.h>
#include <darling/emulation/conversion/fcntl/open.h>

static int report_fd, closed_mask, interrupt_at, fail_at, dup_calls, checkouts, checkout_error;
static int allocated[4], allocated_count;
static struct stat stdio_file;

static void check(int ok, const char* what)
{
	if (!ok) {
		dprintf(report_fd, "FAIL: %s\n", what);
		_exit(1);
	}
}

static void remember(int fd)
{
	check(allocated_count < 4, "descriptor tracking capacity");
	allocated[allocated_count++] = fd;
}

// Match the emulation's negative-errno convention while using real host fds.
static long host_syscall(int number, ...)
{
	va_list args;
	va_start(args, number);
	int ret;
	if (number == __NR_pipe2) {
		int* fds = va_arg(args, int*);
		ret = pipe2(fds, va_arg(args, int));
		if (ret == 0) {
			remember(fds[0]);
			remember(fds[1]);
		}
	} else {
		check(number == __NR_fcntl, "only pipe2 and fcntl are expected");
		int fd = va_arg(args, int);
		int cmd = va_arg(args, int);
		int minimum = va_arg(args, int);
		++dup_calls;
		if (dup_calls == interrupt_at || dup_calls == fail_at) {
			errno = dup_calls == interrupt_at ? EINTR : EMFILE;
			ret = -1;
		} else {
			ret = fcntl(fd, cmd, minimum);
			if (ret >= 0)
				remember(ret);
		}
	}
	va_end(args);
	return ret < 0 ? -errno : ret;
}

static void check_stdio(void)
{
	for (int fd = 0; fd < 3; ++fd) {
		if (closed_mask & (1 << fd)) {
			check(fcntl(fd, F_GETFD) == -1 && errno == EBADF, "closed standard slot stays closed");
		} else {
			struct stat st;
			check(fstat(fd, &st) == 0 && st.st_dev == stdio_file.st_dev && st.st_ino == stdio_file.st_ino,
				"open standard slot keeps its file");
			check(fcntl(fd, F_GETFD) == (fd == 1 ? FD_CLOEXEC : 0), "standard descriptor flags are unchanged");
		}
	}
}

static int checkout(int read_fd, int write_fd, int managed)
{
	(void)managed;
	++checkouts;
	check(fail_at == 0, "no checkout after a relocation error");
	check(read_fd >= 3 && write_fd >= 3, "both endpoints are above stdio before checkout");
	check_stdio();
	check(fcntl(read_fd, F_GETFD) == FD_CLOEXEC && fcntl(write_fd, F_GETFD) == FD_CLOEXEC,
		"both endpoints retain close-on-exec");
	if (checkout_error)
		return checkout_error;
	char byte;
	check(write(write_fd, "x", 1) == 1 && read(read_fd, &byte, 1) == 1 && byte == 'x', "pipe still transfers data");
	close(read_fd);
	close(write_fd);
	return 0;
}

static int spawn_checkout(int read_fd, int materialize, uint64_t ports_ticket, void* requirement, size_t requirement_size,
	int disclaim, uint64_t* generation)
{
	(void)read_fd; (void)materialize; (void)ports_ticket; (void)requirement; (void)requirement_size; (void)disclaim; (void)generation;
	check(0, "a plain exec uses the plain checkout");
	return 0;
}

#define LINUX_SYSCALL host_syscall
#define close_internal close
// EMFILE and EINTR have the same values in Linux and BSD.
static int errno_linux_to_bsd(int err) { return err; }
#define dserver_rpc_checkout(fd, managed) checkout(fd, dserver_execve_pipe[1], managed)
#define dserver_rpc_spawn_exec_checkout spawn_checkout
#include EXEC_CHECKOUT_PIPE_INC

static int run_case(int mask, int interrupt, int failure, int rpc_error)
{
	pid_t child = fork();
	check(child >= 0, "fork test case");
	if (child == 0) {
		alarm(5);
		closed_mask = mask;
		interrupt_at = interrupt;
		fail_at = failure;
		checkout_error = rpc_error;
		int fd = open("/dev/null", O_RDWR | O_CLOEXEC);
		check(fd >= 3 && fstat(fd, &stdio_file) == 0, "prepare standard streams");
		for (int i = 0; i < 3; ++i) {
			check(dup2(fd, i) == i, "initialize standard stream");
			check(fcntl(i, F_SETFD, i == 1 ? FD_CLOEXEC : 0) == 0, "initialize descriptor flags");
			if (mask & (1 << i))
				close(i);
		}
		close(fd);

		check(setup_pipe() == (failure ? -EMFILE : rpc_error), "setup returns the original result");
		check(checkouts == (failure ? 0 : 1), "checkout occurs only after successful relocation");
		if (interrupt)
			check(dup_calls > interrupt, "interrupted duplication was retried");
		check_stdio();
		for (int i = 0; i < allocated_count; ++i)
			check(fcntl(allocated[i], F_GETFD) == -1 && errno == EBADF, "no original or replacement descriptor leaks");
		_exit(0);
	}
	int status;
	check(waitpid(child, &status, 0) == child, "wait for test case");
	int passed = WIFEXITED(status) && WEXITSTATUS(status) == 0;
	printf("%s: closed-mask=%d EINTR-at=%d EMFILE-at=%d checkout-error=%d\n",
		passed ? "PASS" : "FAIL", mask, interrupt, failure, rpc_error);
	return !passed;
}

int main(void)
{
	report_fd = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 3);
	if (report_fd < 0)
		return 1;
	int failures = 0;
	for (int mask = 0; mask < 8; ++mask)
		failures += run_case(mask, 0, 0, 0);
	failures += run_case(7, 1, 0, 0);
	failures += run_case(7, 0, 1, 0);
	failures += run_case(7, 0, 2, 0);
	failures += run_case(7, 0, 0, -ENOMEM);
	close(report_fd);
	return failures != 0;
}
