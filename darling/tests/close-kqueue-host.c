// close() of a kqueue descriptor must drop other kqueues' registrations of that number, before
// libkqueue releases it. Runs the production close.c against a stand-in for libkqueue.
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <unistd.h>

#include <darling/emulation/common/guarded/table.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bpf/bpf_device.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bsdthread/cancelable.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/nosigpipe.h>
#include <darling/emulation/xnu_syscall/bsd/helper/network/sockopt_extra.h>
#include <darling/emulation/xnu_syscall/bsd/impl/kqueue/kqueue.h>
#include <darling/emulation/xnu_syscall/bsd/impl/select/select.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>

static int kqueue_fd = -1;
static int guarded_fd = -1;
static int dropped_fd = -1;
static bool dropped_while_open;

int kqueue_close(int fd)
{
	if (fd != kqueue_fd)
		return 0;
	close(fd); // the last reference: libkqueue releases the number
	return 1;
}

void kqueue_closed_fd(int fd)
{
	dropped_fd = fd;
	dropped_while_open = fcntl(fd, F_GETFD) >= 0;
}

int guard_table_check(int fd, guard_flags_t flags) { return fd == guarded_fd && flags == guard_flag_prevent_close; }
void __simple_kprintf(const char* format, ...) { (void)format; }
void bpf_device_close(int fd) { (void)fd; }
void nosigpipe_close(int fd) { (void)fd; }
void select_fd_closed(int fd) { (void)fd; }
void sockopt_extra_closed(int fd) { (void)fd; }
bool pthread_testcancel_presyscall(void) { return false; }
int errno_linux_to_bsd(int error) { return error; }

long linux_syscall(long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	return nr == __NR_close && close(a1) == 0 ? 0 : -1;
}

static int check(const char* name, int fd)
{
	long result = sys_close_nocancel(fd);
	int ok = result == 0 && dropped_fd == fd && dropped_while_open && fcntl(fd, F_GETFD) < 0;
	printf("%s %s: result %ld, dropped fd %d (closed %d), while open %d\n",
		ok ? "PASS" : "FAIL", name, result, dropped_fd, fd, dropped_while_open);
	dropped_fd = -1;
	dropped_while_open = false;
	return !ok;
}

// close() of a guarded descriptor does nothing, so its registrations stay
static int check_guarded(void)
{
	guarded_fd = dup(0);
	long result = sys_close_nocancel(guarded_fd);
	int ok = result == 0 && dropped_fd == -1 && fcntl(guarded_fd, F_GETFD) >= 0;
	printf("%s guarded descriptor: result %ld, dropped fd %d\n", ok ? "PASS" : "FAIL", result, dropped_fd);
	return !ok;
}

int main(void)
{
	int failures = check("ordinary descriptor", dup(0));
	kqueue_fd = dup(0);
	failures += check("kqueue descriptor", kqueue_fd);
	failures += check_guarded();
	return failures != 0;
}
