#include <darling/emulation/xnu_syscall/bsd/impl/process/fork.h>

#include <_libkernel_init.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/signal/duct_signals.h>
#include <darling/emulation/common/bsdthread/per_thread_wd.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/fchdir.h>
#include <darling/emulation/xnu_syscall/bsd/impl/bsdthread/pthread_fchdir.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/linux_premigration/elfcalls_wrapper.h>
#include <darling/emulation/other/mach/lkm.h>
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

	// Fork through the host libc rather than with a raw syscall. Its fork()
	// runs the atfork handlers of host libraries, takes the host allocator's
	// locks so that the child does not inherit them held by threads that no
	// longer exist, and updates the thread state the host libc keeps (such as
	// the cached thread ID). The child code below and the RPC socket refresh
	// in the loader both use the host allocator.
	ret = native_fork();
	if (ret != 0)
	{
		psynch_inproc_postfork_parent(&psynch_sigmask);
		kqueue_postfork(false);
		ksyn_restore_signals(&kqueue_sigmask);
	}

	if (ret < 0)
		ret = errno_linux_to_bsd(ret);
	else if (ret == 0)
	{
		// in the child
		dserver_ring_postfork_child();
		psynch_inproc_postfork_child(&psynch_sigmask);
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

		// only guard the lifetime pipe if it's used.
		if (newReadFd != -1)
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
		// The child inherits our special ports (e.g. the bootstrap port) when it
		// checks in with darlingserver, so we must not return before that.
		// Only a fork that created a child waits: no child checks in after a
		// failed one.
		while (dserver_rpc_fork_wait_for_child() == -LINUX_EINTR)
			;
	}

#if defined(__ppc__)
	// the ppc ___fork and ___vfork stubs tell the child by r4: 1 in the child, 0 in the parent
	int in_child = ret == 0;
	__asm__ __volatile__("lwz r4, %0" :: "m"(in_child) : "r4");
#endif
	return ret;
}
