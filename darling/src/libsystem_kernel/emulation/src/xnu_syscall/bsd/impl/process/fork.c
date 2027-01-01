#include <darling/emulation/xnu_syscall/bsd/impl/process/fork.h>

#include <_libkernel_init.h>

#include <libsimple/lock.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/common/internal_fd.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/conversion/signal/duct_signals.h>
#include <darling/emulation/common/bsdthread/per_thread_wd.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/fchdir.h>
#include <darling/emulation/xnu_syscall/bsd/impl/bsdthread/pthread_fchdir.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/linux_premigration/elfcalls_wrapper.h>
#include <darling/emulation/other/mach/lkm.h>
#include <darling/emulation/linux_premigration/signal/sigexc.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getuid.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/close.h>
#include <darling/emulation/common/guarded/table.h>
#include <darling/emulation/xnu_syscall/bsd/helper/misc/nofile_limit.h>
#include <darling/emulation/xnu_syscall/bsd/helper/bpf/bpf_device.h>
#include <darling/emulation/xnu_syscall/bsd/impl/kqueue/kqueue.h>
#include <darling/emulation/xnu_syscall/bsd/impl/aio/aio.h>
#include <darling/emulation/xnu_syscall/bsd/impl/misc/os_fault_with_payload.h>
#include <darling/emulation/common/tsd.h>
#include <darling/emulation/xnu_syscall/bsd/impl/bsdthread/bsdthread_register.h>
#include <darling/emulation/xnu_syscall/bsd/impl/bsdthread/workq_kernreturn.h>
#include <darling/emulation/xnu_syscall/bsd/impl/psynch/psynch_inproc.h>
#include <darling/emulation/xnu_syscall/mach/impl/mach_sq.h>

#include <darlingserver/rpc.h>
#include <darling/emulation/linux_premigration/resources/dserver-rpc-ring.h>

extern _libkernel_functions_t _libkernel_functions;

extern void ksyn_block_signals(unsigned long long* old);
extern void ksyn_restore_signals(const unsigned long long* old);

struct fork_sync_node {
	int read_fd;
	struct fork_sync_node* next;
};

// Serializes creating and closing the per-fork sync pipe's write end across
// concurrent forks so no unrelated child inherits it and delays the parent's EOF,
// and tracks waiting parent read ends so concurrent children close them.
static libsimple_lock_t fork_sync_lock = LIBSIMPLE_LOCK_INITIALIZER;
static struct fork_sync_node* fork_sync_readers = NULL;

#if defined(__x86_64__) || defined(__i386__)
// The ___fork stub reserves stack space of its own before it enters
// __darling_bsd_syscall, so this function is not entered with the stack
// alignment the ABI promises. The host libc's fork() may rely on it.
__attribute__((force_align_arg_pointer))
#endif
long sys_fork(void)
{
	int ret;
	int wdfd = get_perthread_wd();
	unsigned long long psynch_sigmask;
	unsigned long long kqueue_sigmask;
	// The child may check in after this process has died, when the kernel already reports the container's
	// reaper as its parent, so it names the process that forked it itself.
	int forker_pid = (int)LINUX_SYSCALL0(__NR_getpid);
	int forker_tid = (int)LINUX_SYSCALL0(__NR_gettid);

	// A signal handler that closes a descriptor needs the locks kqueue_prefork() holds.
	ksyn_block_signals(&kqueue_sigmask);
	// Before psynch: libkqueue takes pthread mutexes, which psynch serves.
	kqueue_prefork();
	psynch_inproc_prefork(&psynch_sigmask);

	int sync_pipe[2] = { -1, -1 };
	struct fork_sync_node sync_node = { -1, NULL };
	libsimple_lock_lock(&fork_sync_lock);
	long pipe_err = LINUX_SYSCALL(__NR_pipe2, sync_pipe, LINUX_O_CLOEXEC);
	if (pipe_err < 0)
	{
		sync_pipe[0] = -1;
		sync_pipe[1] = -1;
		// Do not fall back to dserver_rpc_fork_wait_for_child(): darlingserver posts
		// _dtapeForkWaitSemaphore on every fork check-in, so earlier pipe-sync forks
		// leave stale tokens on it. Darling never lowers Linux RLIMIT_NOFILE, so pipe2
		// fails only on real host fd or memory exhaustion.
		ret = (pipe_err == -LINUX_ENOMEM) ? -LINUX_ENOMEM : -LINUX_EAGAIN;
	}
	else
	{
		// Keep the pipe out of the numbers the program uses: in a process with closed
		// standard descriptors it would take 0-2, and another thread's dup2() onto
		// them would replace the end we read.
		sync_pipe[0] = darling_internal_fd(sync_pipe[0]);
		sync_pipe[1] = darling_internal_fd(sync_pipe[1]);

		// Fork through the host libc rather than with a raw syscall. Its fork()
		// runs the atfork handlers of host libraries, takes the host allocator's
		// locks so that the child does not inherit them held by threads that no
		// longer exist, and updates the thread state the host libc keeps (such as
		// the cached thread ID). The child code below and the RPC socket refresh
		// in the loader both use the host allocator.
		ret = native_fork();
	}
	if (ret != 0)
	{
		if (sync_pipe[1] >= 0)
			LINUX_SYSCALL(__NR_close, sync_pipe[1]);
		if (ret > 0 && sync_pipe[0] >= 0)
		{
			sync_node.read_fd = sync_pipe[0];
			sync_node.next = fork_sync_readers;
			fork_sync_readers = &sync_node;
		}
		else if (ret < 0 && sync_pipe[0] >= 0)
		{
			LINUX_SYSCALL(__NR_close, sync_pipe[0]);
			sync_pipe[0] = -1;
		}
		libsimple_lock_unlock(&fork_sync_lock);
		psynch_inproc_postfork_parent(&psynch_sigmask);
		kqueue_postfork(false);
		ksyn_restore_signals(&kqueue_sigmask);
	}

	if (ret < 0)
		ret = errno_linux_to_bsd(ret);
	else if (ret == 0)
	{
		// in the child
		libsimple_lock_init(&fork_sync_lock);
		LINUX_SYSCALL(__NR_close, sync_pipe[0]);
		for (struct fork_sync_node* n = fork_sync_readers; n != NULL; n = n->next)
			LINUX_SYSCALL(__NR_close, n->read_fd);
		fork_sync_readers = NULL;

		dserver_ring_postfork_child();
		psynch_inproc_postfork_child(&psynch_sigmask);
		// before signals are let through again
		sigexc_kqueue_postfork_child();
		kqueue_postfork(true);
		ksyn_restore_signals(&kqueue_sigmask);
		mach_sq_postfork_child();

		/* release the maximum-protection table lock if another, now-gone
		 * thread held it when we forked (see mman.c). */
		extern void __darling_maxprot_after_fork(void);
		__darling_maxprot_after_fork();

		// Reset mldr's locks before the guard table closes the parent's descriptors through
		// its socket bitmap (the raw syscall path does not run the host's atfork handlers).
		__darling_elf_postfork_child();

		// the old RPC FD will be closed in `guard_table_postfork_child`;
		// we don't need to close it ourselves.
		// that should also take care of closing descriptors for any other threads.
		guard_table_postfork_child();
		nofile_limit_postfork_child();
		bpf_device_postfork_child();
		workq_postfork_child(forker_tid);
#if defined(TEST) || !defined(VARIANT_DYLD)
		extern void vchroot_icase_postfork_child(void);
		vchroot_icase_postfork_child();
#endif

		/* The child inherits no asynchronous I/O requests. */
		aio_postfork_child();
		os_fault_with_payload_postfork_child();

		// create a new dserver RPC socket
		__dserver_per_thread_socket_refresh();
		int newReadFd = __dserver_process_lifetime_pipe_refresh();

		// guard it
		guard_entry_options_t options;
		options.close = __dserver_close_socket;
		guard_table_add(__dserver_per_thread_socket(), guard_flag_prevent_close | guard_flag_close_on_fork, &options);

		// only guard the lifetime pipe if it's used. Where there is no pipe to check in (newReadFd is -1),
		// mldr may still hold a descriptor in its place, which the program must not close.
		if (__dserver_get_process_lifetime_pipe() != -1)
		{
			options.close = __dserver_close_process_lifetime_pipe;
			guard_table_add(__dserver_get_process_lifetime_pipe(), guard_flag_prevent_close | guard_flag_close_on_fork, &options);
		}

		int dummy_stack_variable;
		if (dserver_rpc_checkin(true, forker_pid, &dummy_stack_variable, newReadFd) < 0) {
			// we can't do ANYTHING if darlingserver fails to acknowledge us
			__simple_printf("Failed to checkin with darlingserver after fork\n");
			__simple_abort();
		}
		dserver_ring_postfork_checkin();
		__uidgid_postfork_child();
		LINUX_SYSCALL(__NR_close, sync_pipe[1]);
		if (bsdthread_registered())
			set_thread_handles(_pthread_getspecific_direct(_PTHREAD_TSD_SLOT_PTHREAD_SELF));

		// Darling libSystem performs kqueue cleanup in its child hook.
		// When another libSystem calls fork, libkernel owns this step.
		if (_darling_libkernel_functions == NULL)
			kqueue_atfork();

		// A retained override would mask later chdir calls in the child.
		if (wdfd >= 0 && sys_fchdir(wdfd) == 0)
			sys_pthread_fchdir(-1);

		__dserver_close_process_lifetime_pipe(newReadFd);
	}
	else
	{
		// The child inherits our special ports (e.g. the bootstrap port) and
		// becomes visible in darlingserver's process registry when it checks in,
		// so we must not return before that. A per-fork pipe avoids cross-wakeups
		// across concurrent forks and wakes on EOF if the child dies before check-in.
		char buf[16];
		long r;
		do {
			r = LINUX_SYSCALL(__NR_read, sync_pipe[0], buf, sizeof(buf));
		} while (r > 0 || r == -LINUX_EINTR);

		unsigned long long sync_sigmask;
		ksyn_block_signals(&sync_sigmask);
		libsimple_lock_lock(&fork_sync_lock);
		for (struct fork_sync_node** pp = &fork_sync_readers; *pp != NULL; pp = &(*pp)->next)
		{
			if (*pp == &sync_node)
			{
				*pp = sync_node.next;
				break;
			}
		}
		// Close before unlocking: a fork between the two would leave its child with a
		// descriptor that is no longer on the list.
		LINUX_SYSCALL(__NR_close, sync_pipe[0]);
		libsimple_lock_unlock(&fork_sync_lock);
		ksyn_restore_signals(&sync_sigmask);
	}

#if defined(__ppc__)
	// the ppc ___fork and ___vfork stubs tell the child by r4: 1 in the child, 0 in the parent
	int in_child = ret == 0;
	__asm__ __volatile__("lwz r4, %0" :: "m"(in_child) : "r4");
#endif
	return ret;
}
