#include <darling/emulation/xnu_syscall/bsd/impl/misc/ptrace.h>

#include <sys/errno.h>
#include <stddef.h>
#include <sys/signal.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/impl/signal/kill.h>
#include <darling/emulation/conversion/signal/duct_signals.h>
#include <darling/emulation/conversion/signal/sigaction.h>
#include <darling/emulation/linux_premigration/signal/sigexc.h>
#include <darling/emulation/xnu_syscall/bsd/impl/process/wait4.h>
#include <darling/emulation/xnu_syscall/bsd/impl/process/waitid.h>
#include <darling/emulation/conversion/process/wait4.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/read.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getppid.h>

#include <darlingserver/rpc.h>

// faster than sys_getpid(), because it caches the PID
extern int getpid(void);

#define TRACEE_MAX 64
#define LINUX_POLLIN 0x0001

// Filled in natively also in the big-endian ppc build: linux_abi_call() converts what ppoll() takes (linux_abi.h).
struct linux_pollfd_tracee {
	int fd;
	short events;
	short revents;
};

struct linux_timespec_tracee {
	long tv_sec;
	long tv_nsec;
};

// Processes this process attached to; 0 marks a free slot.
static int tracees[TRACEE_MAX];

static void tracee_add(int pid)
{
	for (int i = 0; i < TRACEE_MAX; i++)
	{
		if (__atomic_load_n(&tracees[i], __ATOMIC_ACQUIRE) == pid)
			return;
	}
	for (int i = 0; i < TRACEE_MAX; i++)
	{
		int expected = 0;
		if (__atomic_compare_exchange_n(&tracees[i], &expected, pid, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
			return;
	}
}

static void tracee_remove(int pid)
{
	for (int i = 0; i < TRACEE_MAX; i++)
	{
		int expected = pid;
		__atomic_compare_exchange_n(&tracees[i], &expected, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
	}
}

// Reads the start of /proc/<pid>/<name>, terminated with a zero. Returns the length, or 0 if it cannot be read.
static int tracee_proc_read(int pid, const char* name, char* buf, int size)
{
	char path[32] = "/proc/";
	int len = 6;
	char digits[12];
	int nd = 0;
	for (unsigned v = (unsigned) pid; v != 0; v /= 10)
		digits[nd++] = '0' + (v % 10);
	while (nd > 0)
		path[len++] = digits[--nd];
	path[len++] = '/';
	while (*name != '\0')
		path[len++] = *name++;
	path[len] = '\0';

	int fd = sys_open_nocancel(path, BSD_O_RDONLY, 0);
	if (fd < 0)
		return 0;
	int n = sys_read_nocancel(fd, buf, size - 1);
	close_internal(fd);
	if (n <= 0)
		return 0;
	buf[n] = '\0';
	return n;
}

// Reads the state of a process from /proc/<pid>/stat: the state letter ('R', 'S', 'T', 'Z', ...), or 0 if it cannot be
// read (for example because the process is gone). For a process that has exited, *out_exit_code is its exit status in the
// Linux wait status format, or 0 if it cannot be known.
char tracee_proc_state(int pid, int* out_exit_code)
{
	*out_exit_code = 0;
	char buf[1024];
	int n = tracee_proc_read(pid, "stat", buf, sizeof(buf));
	if (n == 0)
		return 0;

	// the command name may contain anything, so count fields from the last ')'
	char* p = buf + n;
	while (p > buf && *p != ')')
		p--;
	if (*p != ')')
		return 0;
	p++;

	// fields after the name start at field 3 (state); exit_code is field 52
	int field = 2;
	char state = 0;
	long exit_code = 0;
	while (*p != '\0')
	{
		while (*p == ' ')
			p++;
		if (*p == '\0')
			break;
		field++;
		if (field == 3)
			state = *p;
		if (field == 52)
		{
			for (; *p >= '0' && *p <= '9'; p++)
				exit_code = exit_code * 10 + (*p - '0');
			break;
		}
		while (*p != ' ' && *p != '\0')
			p++;
	}
	if (state == 'Z' && field == 52)
		*out_exit_code = (int) exit_code;
	return state;
}

int exit_status_linux_to_bsd(int linux_status)
{
	return (linux_status & ~0x7f) | signum_linux_to_bsd(linux_status & 0x7f);
}

// The BSD wait status of a traced process that has exited. Linux keeps it until the real parent reaps the process; the
// parent then reports it to darlingserver (see sys_wait4_common()), which may take a moment. Returns 0 if the status
// does not become known, which is when the parent does not wait for its children (SIGCHLD ignored).
static int tracee_exit_status(int pid)
{
	for (int attempt = 0; attempt < 100; attempt++)
	{
		int exit_code;
		int32_t status = 0;
		bool known = false;

		if (tracee_proc_state(pid, &exit_code) == 'Z')
			return exit_status_linux_to_bsd(exit_code);
		if (dserver_rpc_take_tracee_status(pid, &known, &status) < 0)
			break;
		if (known)
			return status;

		struct linux_timespec_tracee nap = { 0, 1000000 };
		LINUX_SYSCALL(__NR_nanosleep, &nap, NULL);
	}
	return 0;
}

long ptrace_wait_tracee(int pid, int* bsd_status, int nohang)
{
	int candidates[TRACEE_MAX];
	struct linux_pollfd_tracee fds[TRACEE_MAX];
	int count = 0;

	if (pid != -1 && pid <= 0)
		return -LINUX_ECHILD;

	for (int i = 0; i < TRACEE_MAX; i++)
	{
		int p = __atomic_load_n(&tracees[i], __ATOMIC_ACQUIRE);
		if (p != 0 && (pid == -1 || pid == p))
			candidates[count++] = p;
	}
	if (count == 0)
		return -LINUX_ECHILD;

	int nfds = 0;
	for (int i = 0; i < count; i++)
	{
		int pidfd = LINUX_SYSCALL(__NR_pidfd_open, candidates[i], 0);
		if (pidfd < 0)
		{
			// gone already, and reaped by its real parent
			for (int j = 0; j < nfds; j++)
				LINUX_SYSCALL(__NR_close, fds[j].fd);
			tracee_remove(candidates[i]);
			*bsd_status = tracee_exit_status(candidates[i]);
			return candidates[i];
		}
		candidates[nfds] = candidates[i];
		fds[nfds].fd = pidfd;
		fds[nfds].events = LINUX_POLLIN;
		fds[nfds].revents = 0;
		nfds++;
	}

	struct linux_timespec_tracee zero = { 0, 0 };
	long ret = LINUX_SYSCALL(__NR_ppoll, fds, nfds, nohang ? &zero : NULL, NULL, 8);

	int ready = -1;
	for (int i = 0; i < nfds; i++)
	{
		if (ready < 0 && fds[i].revents != 0)
			ready = i;
		LINUX_SYSCALL(__NR_close, fds[i].fd);
	}

	if (ret < 0)
		return ret;
	if (ret == 0 || ready < 0)
		return 0;

	tracee_remove(candidates[ready]);
	*bsd_status = tracee_exit_status(candidates[ready]);
	return candidates[ready];
}

bool ptrace_has_tracee(int pid)
{
	if (pid != -1 && pid <= 0)
		return false;

	for (int i = 0; i < TRACEE_MAX; i++)
	{
		int p = __atomic_load_n(&tracees[i], __ATOMIC_ACQUIRE);
		if (p != 0 && (pid == -1 || pid == p))
			return true;
	}
	return false;
}

void ptrace_forget_tracee(int pid)
{
	tracee_remove(pid);
}

long ptrace_wait_tracee_stop(int pid, int* bsd_status)
{
	if (pid != -1 && pid <= 0)
		return 0;

	for (int i = 0; i < TRACEE_MAX; i++)
	{
		int p = __atomic_load_n(&tracees[i], __ATOMIC_ACQUIRE);
		int32_t signal = 0;

		if (p == 0 || (pid != -1 && pid != p))
			continue;
		// a tracee that is gone or no longer ours has no stop to report; its exit is reported by wait4 as before
		if (dserver_rpc_take_sigexc_stop(p, &signal) >= 0 && signal > 0)
		{
			*bsd_status = 0x7f | (signal << 8);
			return p;
		}
	}
	return 0;
}

// Whether dyld has installed the target's signal handlers (darling_sigexc_self()): the "SigCgt:" line of
// /proc/<pid>/status, a hexadecimal mask, has the signal of send_attach_stop() and the last one that is installed for
// every program.
static bool handles_signals(int pid)
{
	const unsigned long long wanted = (1ull << (LINUX_SIGSTKFLT - 1)) | (1ull << (LINUX_SIGPWR - 1));
	static const char field[] = "\nSigCgt:";
	char buf[4096];
	unsigned long long caught = 0;

	if (tracee_proc_read(pid, "status", buf, sizeof(buf)) == 0)
		return false;
	for (const char* p = buf; *p != '\0'; p++)
	{
		int i = 0;
		while (field[i] != '\0' && p[i] == field[i])
			i++;
		if (field[i] != '\0')
			continue;
		for (p += i; *p == ' ' || *p == '\t'; p++)
			;
		for (;; p++)
		{
			if (*p >= '0' && *p <= '9')
				caught = caught << 4 | (*p - '0');
			else if (*p >= 'a' && *p <= 'f')
				caught = caught << 4 | (*p - 'a' + 10);
			else
				return (caught & wanted) == wanted;
		}
	}
	return false;
}

// A process that has just been started has no signal handlers until dyld runs, and the stop of an attach would end it. A
// tracer set by then would also give it the SIGTRAP of an exec under PT_TRACE_ME. Waits until it is that far; a process
// that does not get there in five seconds is no Darling process or hangs, and the attach takes its course.
static void wait_until_started(int pid)
{
	if (pid <= 0)
		return;
	for (int attempt = 0; attempt < 5000 && !handles_signals(pid); attempt++)
	{
		int exit_code;
		char state = tracee_proc_state(pid, &exit_code);
		if (state == 0 || state == 'Z' || state == 'X')
			return;
		struct linux_timespec_tracee nap = { 0, 1000000 };
		LINUX_SYSCALL(__NR_nanosleep, &nap, NULL);
	}
}

// The stop of an attach. The target handles it (SIGSTKFLT) also if its signals are not reported to the debugger yet.
static void send_attach_stop(int pid)
{
	LINUX_SYSCALL(__NR_kill, pid, LINUX_SIGSTKFLT);
}

// A process started with POSIX_SPAWN_START_SUSPENDED waits for SIGCONT with its signals blocked, so it cannot run the
// handler that reports the attach stop (the SIGSTOP just sent) to the debugger. Let it continue: the handler runs
// first, and the process is then held by the debugger's exception handling like any other attached process.
static void resume_stopped_at_start(int pid)
{
	bool stopped = false;
	if (dserver_rpc_stopped_at_start(pid, &stopped) >= 0 && stopped)
		sys_kill(pid, SIGCONT, 1);
}

static bool is_attached_by_caller(int pid)
{
	for (int i = 0; i < TRACEE_MAX; i++)
	{
		if (__atomic_load_n(&tracees[i], __ATOMIC_ACQUIRE) == pid)
			return true;
	}
	return false;
}

static bool is_child_of_caller(int pid)
{
	// waitid() fails with ECHILD for a process that is not a child, whatever state it is in
	return sys_waitid_nocancel(1 /* P_PID */, pid, NULL, BSD_WNOHANG | BSD_WEXITED | BSD_WSTOPPED | BSD_WCONTINUED | BSD_WNOWAIT) >= 0;
}

// Marks `pid` as traced the classic way (PT_ATTACH, PT_TRACE_ME): darlingserver holds it at each signal
static void trace_classic(int pid)
{
	int ret = dserver_rpc_ptrace_classic(pid);
	if (ret < 0) {
		__simple_printf("dserver_rpc_ptrace_classic failed internally: %d", ret);
		__simple_abort();
	}
}

// PT_CONTINUE and PT_DETACH of a classically traced process, which darlingserver holds. *classic says whether
// `pid` is one; if not, nothing was done.
static long ptrace_resume(int pid, int data, bool detach, bool* classic)
{
	int ret = dserver_rpc_ptrace_resume(pid, data, detach, classic);
	// a process that does not exist is for the other path to report
	if (ret < 0 || !*classic)
	{
		*classic = false;
		return 0;
	}
	return errno_linux_to_bsd(-ret);
}

// PT_CONTINUE as XNU (bsd/kern/mach_process.c) answers it: the target resumes, and a non-zero `data` is delivered
// to it as a signal. Only addr == (caddr_t)1 ("continue where it stopped") is supported, as there.
static long ptrace_continue(int pid, void* addr, int data)
{
	// never the kernel or launchd, and never a process group: kill() treats pid <= 0 specially
	if (pid < 2)
		return -EPERM;

	if (addr == (void*) 1 && (unsigned) data < NSIG)
	{
		bool classic = false;
		long result = ptrace_resume(pid, data, false, &classic);
		if (classic)
			return result;
	}

	long ret = sys_kill(pid, 0, 1);
	if (ret < 0 && ret != -EPERM)
		return ret; // ESRCH

	// a process that has exited is gone, also before its parent reaps it
	int exit_code;
	const char state = tracee_proc_state(pid, &exit_code);
	if (state == 'Z' || state == 0)
		return -ESRCH;

	// "Traced by this process" is approximated by "attached by this process, or its child" (the tracer of a
	// PT_TRACE_ME child is its parent): darlingserver has no query for another process's tracer. So a child that is
	// not traced is accepted here where XNU answers EPERM, and the EBUSY for a process traced by another one is EPERM.
	const bool attached = is_attached_by_caller(pid);
	if (!attached && !is_child_of_caller(pid))
		return -EPERM;

	// XNU resumes only a stopped tracee. A process attached with PT_ATTACHEXC is held by its exception handling,
	// which Linux does not see as a stop, so only a PT_TRACE_ME child is checked
	if (!attached && state != 'T' && state != 't')
		return -EBUSY;

	if (addr != (void*) 1)
		return -ENOTSUP;
	// checked before resuming: a failed call must leave the target stopped. Signals that exist on Darwin only
	// (SIGEMT) have no Linux number and cannot be delivered
	if ((unsigned) data >= NSIG || (data != 0 && signum_bsd_to_linux(data) == 0))
		return -EINVAL;

	// a stop that nobody waited for is over: wait4() must not report it after this
	int32_t stop_signal = 0;
	if (attached)
		dserver_rpc_take_sigexc_stop(pid, &stop_signal);

	// resume first: a stop signal passed in `data` must stop the target again, not be cancelled by the SIGCONT
	struct linux_siginfo resume = { .si_signo = LINUX_SIGCONT, .si_code = SIGEXC_SI_RESUME };
	ret = LINUX_SYSCALL(__NR_rt_sigqueueinfo, pid, LINUX_SIGCONT, &resume);
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);
	if (ret >= 0 && data != 0)
		ret = sys_kill(pid, data, 1);
	return ret;
}

long sys_ptrace(int request, int pid, void* addr, int data)
{
	const char* cmd = NULL;
	int ret = -EINVAL;

	switch (request)
	{
		case XNU_PT_PTRACE_ME:
		{
			// ret = LINUX_SYSCALL(__NR_ptrace, LINUX_PTRACE_TRACEME, pid, addr, data);
			
			// if (ret < 0)
			// 	ret = errno_linux_to_bsd(ret);

			// Use darlingserver mechanisms to set a tracing task (->disallow anyone else to attach)
			ret = dserver_rpc_set_tracer(0, sys_getppid());
			if (ret < 0) {
				__simple_printf("dserver_rpc_set_tracer failed internally: %d", ret);
				__simple_abort();
			}
			ret = errno_linux_to_bsd(-ret);
			if (ret == 0)
				trace_classic(getpid());
			
			//return ret;
			cmd = "PT_PTRACE_ME"; break;
		}
		case XNU_PT_KILL:
		{
			ret = sys_kill(pid, SIGKILL, 1);
			// ret = LINUX_SYSCALL(__NR_ptrace, LINUX_PTRACE_KILL, pid, addr, data);
			// if (ret < 0)
			// 	ret = errno_linux_to_bsd(ret);

			// return ret;
			cmd = "PT_KILL"; break;
		}
		case XNU_PT_ATTACHEXC:
		{
			wait_until_started(pid);
			// Use darlingserver mechanisms to set a tracing task (->disallow anyone else to attach)
			ret = dserver_rpc_set_tracer(pid, getpid());
			if (ret < 0) {
				__simple_printf("dserver_rpc_set_tracer failed internally: %d", ret);
				__simple_abort();
			}
			ret = errno_linux_to_bsd(-ret);

			// darlingserver refused the attach (e.g. EBUSY after
			// PT_DENY_ATTACH, when the target's policy enforces it):
			// leave the target alone
			if (ret != 0) {
				cmd = "PT_ATTACHEXC";
				break;
			}

			// before the stop is sent: a target that handles it while its signals are not reported yet takes it as a
			// plain SIGSTOP, which the tracer's wait never sees
			ret = dserver_rpc_ptrace_sigexc(pid, true);
			if (ret < 0) {
				__simple_printf("dserver_rpc_ptrace_sigexc failed internally: %d", ret);
				__simple_abort();
			}
			ret = errno_linux_to_bsd(-ret);

			tracee_add(pid);
			send_attach_stop(pid);
			resume_stopped_at_start(pid);

			cmd = "PT_ATTACHEXC";
			break;
		}
		case XNU_PT_ATTACH:
		{
			wait_until_started(pid);
			ret = dserver_rpc_set_tracer(pid, getpid());
			if (ret < 0) {
				__simple_printf("dserver_rpc_set_tracer failed internally: %d", ret);
				__simple_abort();
			}
			ret = errno_linux_to_bsd(-ret);
			if (ret == 0) {
				// the target is stopped, and PT_CONTINUE resumes it
				trace_classic(pid);
				tracee_add(pid);
				send_attach_stop(pid);
				resume_stopped_at_start(pid);
			}
			cmd = "PT_ATTACH"; break;
		}
		case XNU_PT_DETACH:
		{
			// XNU continues the process as PT_CONTINUE does, signal included (black-box, macOS 10.14.4)
			bool classic = false;
			long result = (unsigned) data < NSIG ? ptrace_resume(pid, data, true, &classic) : 0;
			if (classic)
			{
				if (result == 0)
					tracee_remove(pid);
				ret = result;
				cmd = "PT_DETACH"; break;
			}

			// Tell the tracee to restore original application signal handlers.
			//linux_sigqueue(pid, SIGNAL_SIGEXC_TOGGLE, SIGRT_MAGIC_DISABLE_SIGEXC);

			//ret = 0; //LINUX_SYSCALL(__NR_ptrace, LINUX_PTRACE_DETACH, pid, addr, data);

			ret = dserver_rpc_ptrace_sigexc(pid, false);
			if (ret < 0) {
				__simple_printf("dserver_rpc_ptrace_sigexc failed internally: %d", ret);
				__simple_abort();
			}
			ret = errno_linux_to_bsd(-ret);

			// the caller stops being the target's tracer, and with it the
			// effective parent for wait purposes
			tracee_remove(pid);
			dserver_rpc_set_tracer(pid, 0);

			cmd = "PT_DETACH"; break;
		}
		case XNU_PT_SIGEXC:
		{
			__simple_kprintf("sigexc: self via ptrace\n");

			ret = dserver_rpc_ptrace_sigexc(getpid(), true);
			if (ret < 0) {
				__simple_printf("dserver_rpc_ptrace_sigexc failed internally: %d", ret);
				__simple_abort();
			}
			ret = errno_linux_to_bsd(-ret);

			// return ret;
			cmd = "PT_SIGEXC"; break;
		}
		case XNU_PT_CONTINUE:
		{
			ret = ptrace_continue(pid, addr, data);
			cmd = "PT_CONTINUE"; break;
		}
		case XNU_PT_THUPDATE:
		{
			// Convert thread_t to process ID
			int tid = -1;
			ret = dserver_rpc_tid_for_thread(addr, &tid);
			if (ret < 0) {
				__simple_printf("dserver_rpc_tid_for_thread failed internally: %d", ret);
				__simple_abort();
			} else if (ret > 0) {
				ret = errno_linux_to_bsd(-ret);
				return ret;
			}

			ret = dserver_rpc_ptrace_thupdate(tid, data);
			if (ret < 0) {
				__simple_printf("dserver_rpc_ptrace_thupdate failed internally: %d", ret);
				__simple_abort();
			}
			ret = errno_linux_to_bsd(-ret);

			// return ret;
			cmd = "PT_THUPDATE"; break;
		}
		case XNU_PT_DENY_ATTACH:
		{
			// Recorded by darlingserver, which refuses later attach
			// requests when the process's code signing policy enforces
			// it. The request itself succeeds; callers treat any other
			// result as a failure.
			ret = dserver_rpc_cs_deny_attach();
			if (ret < 0) {
				__simple_printf("dserver_rpc_cs_deny_attach failed internally: %d", ret);
				__simple_abort();
			}
			ret = 0;
			cmd = "PT_DENY_ATTACH"; break;
		}
	}

	if (cmd != NULL)
		__simple_kprintf("ptrace() req=%s, ret=%d\n", cmd, ret);
	else
		__simple_kprintf("ptrace() req=%d\n", request);

	return ret;
}
