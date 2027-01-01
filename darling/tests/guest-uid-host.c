// Linux host test: run with darling/tests/run-guest-uid-host.sh.
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>

void __apply_guest_uid(int32_t uid);
void __apply_inherited_guest_uid(void);
void __uidgid_postfork_child(void);
long sys_settid(int uid, int gid);
long __open_for_emulation(int dfd, const char* path, int linux_flags);
void __getuidgid(int32_t* uid, int32_t* gid);

#define DAC_OVERRIDE (1u << 1)
#define DAC_READ_SEARCH (1u << 2)
#define OTHER (1u << 5)
#define BOTH (DAC_OVERRIDE | DAC_READ_SEARCH)

static int server_uid, server_gid, calls, no_capget, fork_in_call, failures;
static uint32_t effective, permitted;

void __simple_abort(void)
{
	abort();
}

int errno_linux_to_bsd(int error)
{
	return error;
}

int dserver_rpc_uidgid(int uid, int gid, int* old_uid, int* old_gid)
{
	// a fork while another thread is here, holding the lock: the child must not wait for it
	if (fork_in_call) {
		fork_in_call = 0;
		__uidgid_postfork_child();
	}
	if (old_uid)
		*old_uid = server_uid;
	if (old_gid)
		*old_gid = server_gid;
	if (uid != -1)
		server_uid = uid;
	if (gid != -1)
		server_gid = gid;
	return 0;
}

// capset() as Linux does it: nothing changes if a bit outside the permitted set is asked for
long fake_syscall(long nr, ...)
{
	va_list arguments;

	// a file that the guest user may execute but not read
	if (nr == SYS_openat)
		return effective & BOTH ? 5 : -EACCES;
	if (nr == SYS_faccessat2)
		return 0;
	if (nr != SYS_capget && nr != SYS_capset)
		abort();
	va_start(arguments, nr);
	(void) va_arg(arguments, void*);
	uint32_t* data = va_arg(arguments, uint32_t*);
	va_end(arguments);
	calls++;
	if (no_capget)
		return -ENOSYS;
	if (nr == SYS_capget) {
		data[0] = effective;
		data[1] = permitted;
		data[2] = data[3] = data[4] = data[5] = 0;
		return 0;
	}
	if (data[0] & ~data[1])
		return -EPERM;
	effective = data[0];
	permitted = data[1];
	return 0;
}

static void expect(const char* what, long got, long want)
{
	if (got != want) {
		printf("FAIL %s: %ld, expected %ld\n", what, got, want);
		failures++;
	}
}

static void start(uint32_t capabilities)
{
	permitted = effective = capabilities;
	calls = 0;
}

int main(void)
{
	// user 0 after an exec keeps what it has, without a system call
	start(BOTH | OTHER);
	__apply_inherited_guest_uid();
	expect("user 0 at start: calls", calls, 0);

	__apply_guest_uid(501);
	expect("user 501", effective, OTHER);
	expect("user 501: permitted", permitted, BOTH | OTHER);
	__apply_guest_uid(0);
	expect("back to user 0", effective, BOTH | OTHER);

	// only one of the two is permitted: that one is raised, not both at once
	start(DAC_READ_SEARCH | OTHER);
	__apply_guest_uid(501);
	expect("one permitted, user 501", effective, OTHER);
	__apply_guest_uid(0);
	expect("one permitted, user 0", effective, DAC_READ_SEARCH | OTHER);

	start(BOTH);
	no_capget = 1;
	__apply_guest_uid(501);
	expect("no capget: effective", effective, BOTH);
	expect("no capget: calls", calls, 1);
	no_capget = 0;

	// a thread identity, and giving it up
	expect("settid", sys_settid(501, 20), 0);
	expect("settid: uid", server_uid, 501);
	expect("settid: capabilities", effective, 0);
	expect("settid a second time", sys_settid(502, 20), 0);
	expect("revert", sys_settid(-101, -101), 0);
	int32_t uid, gid;
	__getuidgid(&uid, &gid);
	expect("revert: uid", uid, 0);
	expect("revert: gid", gid, 0);
	expect("revert: server uid", server_uid, 0);
	expect("revert: capabilities", effective, BOTH);
	expect("revert without an identity", sys_settid(-101, -101), 0);
	expect("revert without an identity: uid", server_uid, 0);

	// both of two threads take an identity; one goes back first, the other must get its capabilities back too
	sys_settid(501, 20);
	sys_settid(501, 20);
	sys_settid(-101, -101);
	effective = 0; // the other thread's
	sys_settid(-101, -101);
	expect("second revert", effective, BOTH);

	// the capabilities are put back as they were, not as this copy's cached ids suggest: dyld has a cache of its own
	effective = 0;
	expect("execute-only open", __open_for_emulation(-100, "x", 0), 5);
	expect("execute-only open: capabilities", effective, 0);

	// a forked child of a thread that lags behind a return to user 0
	effective = OTHER;
	permitted = BOTH | OTHER;
	__uidgid_postfork_child();
	expect("child of a lagging thread", effective, BOTH | OTHER);

	// an exec of mldr by a guest user other than 0 starts with everything
	sys_settid(501, 20);
	effective = BOTH;
	__apply_inherited_guest_uid();
	expect("user 501 at start", effective, 0);
	sys_settid(-101, -101);

	// a forked child applies the ids of its process, whatever the forking thread had
	sys_settid(501, 20);
	effective = BOTH;
	__uidgid_postfork_child();
	expect("forked child", effective, 0);
	fork_in_call = 1;
	sys_settid(502, 20);

	if (!failures)
		puts("PASS");
	return failures != 0;
}
