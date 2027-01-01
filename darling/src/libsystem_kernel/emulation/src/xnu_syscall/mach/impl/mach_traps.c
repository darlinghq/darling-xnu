#define ioctl __real_ioctl
#include <mach/mach_traps.h>
#include <mach/thread_switch.h>
#include <mach/vm_statistics.h>
#include <mach/kern_return.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <mach/mach_init.h>
#include <mach/vm_page_size.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/xnu_syscall/mach/impl/mach_traps.h>
#include <darling/emulation/xnu_syscall/bsd/impl/mman/mman.h>
#include <darling/emulation/linux_premigration/ext/mremap.h>
#include <darling/emulation/common/simple.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/linux_premigration/signal/sigexc.h>
#include <darling/emulation/xnu_syscall/mach/impl/mach_sq.h>
#include <darling/emulation/xnu_syscall/mach/impl/mach_time.h>
#include <darling/emulation/xnu_syscall/mach/impl/mach_msg_order.h>

#include <darlingserver/rpc.h>
#include <darlingserver/rpc-supplement.h>
#include <darling/emulation/linux_premigration/resources/dserver-rpc-ring.h>

#define UNIMPLEMENTED_TRAP() { char msg[] = "Called unimplemented Mach trap: "; write(2, msg, sizeof(msg)-1); write(2, __FUNCTION__, sizeof(__FUNCTION__)-1); write(2, "\n", 1); }

mach_port_name_t mach_reply_port_impl(void)
{
	unsigned int port_name;
	if (dserver_rpc_mach_reply_port(&port_name) != 0) {
		port_name = MACH_PORT_NULL;
	}
	return port_name;
}

mach_port_name_t thread_self_trap_impl(void)
{
	unsigned int port_name;
	if (!dserver_ring_get_port(dserver_callnum_thread_self_trap, &port_name) &&
		dserver_rpc_thread_self_trap(&port_name) != 0) {
		port_name = MACH_PORT_NULL;
	}
	return port_name;
}

mach_port_name_t host_self_trap_impl(void)
{
	unsigned int port_name;
	if (!dserver_ring_get_port(dserver_callnum_host_self_trap, &port_name) &&
		dserver_rpc_host_self_trap(&port_name) != 0) {
		port_name = MACH_PORT_NULL;
	}
	return port_name;
}

mach_msg_return_t mach_msg_trap_impl(
				mach_msg_header_t *msg,
				mach_msg_option_t option,
				mach_msg_size_t send_size,
				mach_msg_size_t rcv_size,
				mach_port_name_t rcv_name,
				mach_msg_timeout_t timeout,
				mach_port_name_t notify)
{
	return mach_msg_overwrite_trap_impl(msg,
			option, send_size, rcv_size,
			rcv_name, timeout, notify,
			msg, 0);
}

// Out-of-line memory a sender deallocates (MIG's [dealloc] data) is freed here, not by darlingserver: removing it
// from the server side is a server-to-client call into this thread (an munmap) per buffer, one more round trip for
// each such message. See DSERVER_MACH_SEND_CLIENT_FREES_OOL in darlingserver's rpc-supplement.h.
// Test: darling/tests/mach-msg-ool-dealloc.c
#define OOL_FREE_MAX 16
struct ool_free_range { uint64_t start, end; };

// the page ranges of the message's out-of-line buffers with `deallocate` set; 0: none, -1: leave them to the server
// (a layout this does not walk, too many, or a message that can't be read: then the server's copyin fails too, and
// the caller gets MACH_SEND_INVALID_DATA instead of a fault here)
static int ool_free_collect(const mach_msg_header_t* msg, mach_msg_size_t send_size, struct ool_free_range* out)
{
#ifdef __LP64__
	// the header and as many descriptors as are looked at
	struct
	{
		mach_msg_header_t header;
		mach_msg_body_t body;
		uint8_t descriptors[(OOL_FREE_MAX + 1) * 16];
	} copy;
	if (send_size < offsetof(__typeof__(copy), descriptors) + 12)
		return 0; // no room for a descriptor
	const unsigned long wanted = send_size < sizeof(copy) ? send_size : sizeof(copy);
	struct { void* base; unsigned long length; } local = { &copy, wanted }, remote = { (void*) msg, wanted };
	const long length = LINUX_SYSCALL(__NR_process_vm_readv, LINUX_SYSCALL0(__NR_getpid), &local, 1, &remote, 1, 0);
	if (length < (long) sizeof(copy.header))
		return -1;
	if (!(copy.header.msgh_bits & MACH_MSGH_BITS_COMPLEX))
		return 0;
	if (length < (long) offsetof(__typeof__(copy), descriptors))
		return -1;
	const mach_msg_body_t* body = &copy.body;
	const uint8_t* d = copy.descriptors;
	const uint8_t* end = (const uint8_t*) &copy + length;
	int n = 0;
	for (mach_msg_size_t i = 0; i < body->msgh_descriptor_count; i++)
	{
		// every descriptor has its type in its 12th byte; a 64-bit task's are 12 (port) or 16 bytes long
		if (end - d < 12)
			return -1;
		const unsigned type = d[11];
		const size_t size = (type == MACH_MSG_PORT_DESCRIPTOR) ? 12 : 16;
		if (type > MACH_MSG_GUARDED_PORT_DESCRIPTOR || (size_t) (end - d) < size)
			return -1;
		if (type == MACH_MSG_OOL_DESCRIPTOR || type == MACH_MSG_OOL_VOLATILE_DESCRIPTOR)
		{
			const mach_msg_ool_descriptor_t* o = (const mach_msg_ool_descriptor_t*) d;
			if (o->deallocate && o->size != 0)
			{
				const uint64_t a = (uint64_t) (uintptr_t) o->address;
				if (n == OOL_FREE_MAX || a + o->size < a)
					return -1;
				// as XNU's vm_map_copyin(src_destroy): the whole pages of the range (the task's map pages: 4K)
				out[n].start = a & ~4095ull;
				out[n].end = (a + o->size + 4095) & ~4095ull;
				n++;
			}
		}
		d += size;
	}
	return n;
#else
	return 0;
#endif
}

#ifndef VARIANT_DYLD
// milliseconds of the monotonic clock
static uint64_t receive_clock_ms(void)
{
	struct { long tv_sec; long tv_nsec; } now = { 0, 0 };

	LINUX_SYSCALL(__NR_clock_gettime, 1 /* LINUX_CLOCK_MONOTONIC */, &now);
	return (uint64_t) now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
#endif

mach_msg_return_t mach_msg_overwrite_aux_trap_impl(
				mach_msg_header_t *msg,
				mach_msg_option_t option,
				mach_msg_size_t send_size,
				mach_msg_size_t rcv_size,
				mach_port_name_t rcv_name,
				mach_msg_timeout_t timeout,
				mach_port_name_t notify,
				mach_msg_header_t *rcv_msg,
				const struct darling_mach_msg_auxiliary *auxiliary)
{
	int code;
	mach_msg_return_t result;
	struct darling_mach_msg_auxiliary receive_auxiliary;
	bool held = false;

	// simple messages to this task's own ports in shared-queue mode
	if (!auxiliary && mach_sq_msg(msg, option, send_size, rcv_size, rcv_name, timeout, rcv_msg, &result))
		return result;

#ifndef VARIANT_DYLD
	// A signal that runs no handler neither ends a receive nor starts its timeout again.
	uintptr_t interruptions;
	const bool timed = (option & MACH_RCV_MSG) && (option & MACH_RCV_TIMEOUT);
	const uint64_t deadline = timed ? receive_clock_ms() + timeout : 0;
#endif

retry:
	{
		struct ool_free_range ool[OOL_FREE_MAX];
		int nool = (option & MACH_SEND_MSG) ? ool_free_collect(msg, send_size, ool) : 0;

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN
		if (option & MACH_SEND_MSG)
			mach_msg_order_send(msg, send_size);
#endif

#ifndef VARIANT_DYLD
		interruptions = sigexc_interruptions();
#endif

		mach_msg_option_t rpc_options = nool > 0 ? (option | DSERVER_MACH_SEND_CLIENT_FREES_OOL) : option;
		if (held)
			rpc_options |= DSERVER_MACH_RCV_HELD;
		if (auxiliary) {
			code = dserver_rpc_mach_msg_overwrite_aux(msg, rpc_options, send_size, rcv_size, rcv_name, timeout, notify,
				rcv_msg, auxiliary->send, auxiliary->send_size, auxiliary->receive, auxiliary->receive_size,
				auxiliary->receive_vector);
		} else {
			code = dserver_rpc_mach_msg_overwrite(msg, rpc_options, send_size, rcv_size, rcv_name, timeout, notify, rcv_msg);
		}

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN
		// what is in the buffers now: the message sent, unless a message (or with MACH_RCV_LARGE, the header of one
		// too large) was received into the same buffer
		{
			mach_msg_header_t* const rcv_buffer = rcv_msg ? rcv_msg : msg;
			const mach_msg_return_t mr = (code >= 0) ? (code & ~DSERVER_MACH_MSG_OOL_COPIED_IN) : MACH_MSG_SUCCESS;
			const mach_msg_return_t mr_base = mr & ~MACH_MSG_MASK;
			const bool received = (option & MACH_RCV_MSG) && code >= 0 && (
				mr_base == MACH_MSG_SUCCESS ||
				mr_base == MACH_RCV_HEADER_ERROR ||
				mr_base == MACH_RCV_BODY_ERROR ||
				(mr_base == MACH_RCV_TOO_LARGE && !(option & MACH_RCV_LARGE)));
			const bool too_large = (option & MACH_RCV_MSG) && (option & MACH_RCV_LARGE) && code >= 0 && mr_base == MACH_RCV_TOO_LARGE;
			const bool sent = code == -DSERVER_RPC_RESTART_RECEIVE || (code >= 0 &&
				((code & DSERVER_MACH_MSG_OOL_COPIED_IN) || mr_base == MACH_MSG_SUCCESS ||
				(mr_base & 0x10004000u) == 0x10004000u));
			if ((option & MACH_SEND_MSG) && !((received || too_large) && rcv_buffer == msg))
				mach_msg_order_unsend(msg, send_size, sent);
			if (received)
				mach_msg_order_received(rcv_buffer, rcv_size);
			else if (too_large)
				mach_msg_order_header(rcv_buffer, rcv_size, (option & MACH_RCV_LARGE_IDENTITY) != 0);
			if (auxiliary && auxiliary->receive_size && (option & MACH_RCV_MSG) &&
			    (received || mr == MACH_RCV_TOO_LARGE)) {
				uint32_t header[2];
				size_t size = too_large ? sizeof(header[0]) : sizeof(header);
				__builtin_memcpy(header, auxiliary->receive, size);
				linux_le32_array(header, size / sizeof(header[0]));
				__builtin_memcpy(auxiliary->receive, header, size);
			}
		}
#endif

		// copied in (a send's restart only comes after its copyin): XNU has removed the memory by now
		if (nool > 0 && ((code >= 0 && (code & DSERVER_MACH_MSG_OOL_COPIED_IN)) || code == -DSERVER_RPC_RESTART ||
			code == -DSERVER_RPC_RESTART_RECEIVE))
		{
			for (int i = 0; i < nool; i++)
				sys_munmap((void*) (uintptr_t) ool[i].start, ool[i].end - ool[i].start);
		}
		if (nool > 0 && code >= 0)
			code &= ~DSERVER_MACH_MSG_OOL_COPIED_IN;
	}

	if (code < 0) {
		if (code == -DSERVER_RPC_RESTART) {
			// the server could not perform the call because a signal arrived while it needed this thread
			// (e.g. to map memory for a kernel object). nothing was sent and the message is back in our buffer;
			// the signal has been handled by now, so send it again. the caller never sees this, whatever its options.
			goto retry;
		}
		if (code == -DSERVER_RPC_RESTART_RECEIVE) {
			// the signal arrived while the server mapped the out-of-line memory of the message received. it holds that
			// message for this thread; make the receive again, without the send, which is done.
			held = true;
			option &= ~MACH_SEND_MSG;
			send_size = 0;
			if (auxiliary) {
				receive_auxiliary = *auxiliary;
				receive_auxiliary.send = NULL;
				receive_auxiliary.send_size = 0;
				auxiliary = &receive_auxiliary;
			}
			goto retry;
		}
		if (code == -LINUX_EINTR) {
			// when the RPC call returns EINTR, it means we didn't manage to send the RPC message to the server;
			// when the RPC receive operation receives EINTR, it retries the call, meaning we should never see EINTR from an RPC receive.
			// therefore, if we wanted to both send and receive a message, this means the send (which is performed first) was interrupted.
			//
			// we also need to check if the caller wants to know about interrupts. if they want send interrupts, we tell them.
			// if they want receive interrupts, we tell them. otherwise, we retry the call.
			if ((option & MACH_SEND_MSG) != 0 && (option & MACH_SEND_INTERRUPT) != 0) {
				return MACH_SEND_INTERRUPTED;
			} else if ((option & MACH_RCV_MSG) != 0 && (option & MACH_RCV_INTERRUPT) != 0 && !held) {
				return MACH_RCV_INTERRUPTED;
			} else {
				goto retry;
			}
		}
		__simple_printf("mach_msg_overwrite failed (internally): %d\n", code);
		__simple_abort();
	}

#ifndef VARIANT_DYLD
	if (code == MACH_RCV_INTERRUPTED && sigexc_only_unseen_since(interruptions)) {
		if (timed) {
			const uint64_t now = receive_clock_ms();
			timeout = now < deadline ? deadline - now : 0;
		}
		// the send, if there was one, is done
		option &= ~MACH_SEND_MSG;
		send_size = 0;
		if (auxiliary) {
			receive_auxiliary = *auxiliary;
			receive_auxiliary.send = NULL;
			receive_auxiliary.send_size = 0;
			auxiliary = &receive_auxiliary;
		}
		goto retry;
	}
#endif

	return code;
}

mach_msg_return_t mach_msg_overwrite_trap_impl(mach_msg_header_t *msg, mach_msg_option_t option,
	mach_msg_size_t send_size, mach_msg_size_t rcv_size, mach_port_name_t rcv_name,
	mach_msg_timeout_t timeout, mach_port_name_t notify, mach_msg_header_t *rcv_msg,
	mach_msg_size_t rcv_limit)
{
	return mach_msg_overwrite_aux_trap_impl(msg, option, send_size, rcv_size, rcv_name, timeout,
		notify, rcv_msg, NULL);
}

kern_return_t semaphore_signal_trap_impl(
				mach_port_name_t signal_name)
{
	int code = dserver_rpc_semaphore_signal(signal_name);

	if (code < 0) {
		__simple_printf("semaphore_signal failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}
					      
kern_return_t semaphore_signal_all_trap_impl(
				mach_port_name_t signal_name)
{
	int code = dserver_rpc_semaphore_signal_all(signal_name);

	if (code < 0) {
		__simple_printf("semaphore_signal_all failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

kern_return_t semaphore_signal_thread_trap_impl(
				mach_port_name_t signal_name,
				mach_port_name_t thread_name)
{
	UNIMPLEMENTED_TRAP();
	return KERN_FAILURE;
}

#define SEMAPHORE_NSEC_PER_SEC 1000000000ull

// The four semaphore wait traps share this. The server answers -DSERVER_RPC_RESTART when one of Darling's own
// interrupts of the thread (a suspension, or a call the server makes the thread perform) ended the wait;
// in XNU, these don't end the wait, so wait again. The semaphore of a *_signal variant has been signaled by
// then, so only the wait is made again, and a timed wait keeps its original deadline (darling_monotonic_ns()
// counts nanoseconds, which mach_absolute_time() does not on arm64).
// Test: tests/mach-semaphore-thread-suspend.c in the main tree.
static kern_return_t semaphore_wait_common(const char* name, mach_port_name_t wait_name, mach_port_name_t signal_name,
		bool timed, unsigned int sec, clock_res_t nsec)
{
	uint64_t deadline = 0;

	if (timed) {
		deadline = darling_monotonic_ns() + (uint64_t)sec * SEMAPHORE_NSEC_PER_SEC + (uint32_t)nsec;
	}

	for (;;) {
		int code;

		if (signal_name != MACH_PORT_NULL) {
			code = timed
				? dserver_rpc_semaphore_timedwait_signal(wait_name, signal_name, sec, nsec)
				: dserver_rpc_semaphore_wait_signal(wait_name, signal_name);
		} else {
			code = timed
				? dserver_rpc_semaphore_timedwait(wait_name, sec, nsec)
				: dserver_rpc_semaphore_wait(wait_name);
		}

		if (code == -DSERVER_RPC_RESTART) {
			signal_name = MACH_PORT_NULL;
			if (timed) {
				uint64_t now = darling_monotonic_ns();
				if (now >= deadline) {
					return KERN_OPERATION_TIMED_OUT;
				}
				uint64_t remaining = deadline - now;
				sec = (unsigned int)(remaining / SEMAPHORE_NSEC_PER_SEC);
				nsec = (clock_res_t)(remaining % SEMAPHORE_NSEC_PER_SEC);
			}
			continue;
		}

		if (code < 0) {
			// the server is gone (the container is shutting down)
			if (code == -LINUX_EINTR || code == -LINUX_ECONNREFUSED) {
				return KERN_ABORTED;
			}
			__simple_printf("%s failed (internally): %d\n", name, code);
			__simple_abort();
		}

		return code;
	}
}

kern_return_t semaphore_wait_trap_impl(
				mach_port_name_t wait_name)
{
	return semaphore_wait_common("semaphore_wait", wait_name, MACH_PORT_NULL, false, 0, 0);
}

kern_return_t semaphore_wait_signal_trap_impl(
				mach_port_name_t wait_name,
				mach_port_name_t signal_name)
{
	return semaphore_wait_common("semaphore_wait_signal", wait_name, signal_name, false, 0, 0);
}

kern_return_t semaphore_timedwait_trap_impl(
				mach_port_name_t wait_name,
				unsigned int sec,
				clock_res_t nsec)
{
	return semaphore_wait_common("semaphore_timedwait", wait_name, MACH_PORT_NULL, true, sec, nsec);
}

kern_return_t semaphore_timedwait_signal_trap_impl(
				mach_port_name_t wait_name,
				mach_port_name_t signal_name,
				unsigned int sec,
				clock_res_t nsec)
{
	return semaphore_wait_common("semaphore_timedwait_signal", wait_name, signal_name, true, sec, nsec);
}

kern_return_t clock_sleep_trap_impl(
				mach_port_name_t clock_name,
				sleep_type_t sleep_type,
				int sleep_sec,
				int sleep_nsec,
				mach_timespec_t	*wakeup_time)
{
	UNIMPLEMENTED_TRAP();
	return KERN_FAILURE;
}

kern_return_t _kernelrpc_mach_vm_allocate_trap_impl(
				mach_port_name_t target,
				mach_vm_offset_t *addr,
				mach_vm_size_t size,
				int flags)
{
	if (target != 0 && target != mach_task_self())
	{
		int code = dserver_rpc_mach_vm_allocate(target, addr, size, flags);

		if (code < 0) {
			__simple_printf("mach_vm_allocate failed (internally): %d\n", code);
			__simple_abort();
		}

		return code;
	}
	else
	{
		// mach_vm_allocate(), unlike mach_vm_map(), succeeds for an empty size, and for ANYWHERE
		// it does not read *addr.
		if (size == 0) {
			*addr = 0;
			return KERN_SUCCESS;
		}

		mach_vm_offset_t map_addr = (flags & VM_FLAGS_ANYWHERE) ? 0 : *addr;
		kern_return_t kr = _kernelrpc_mach_vm_map_trap_impl(target, &map_addr,
				size, 0, flags, VM_PROT_READ | VM_PROT_WRITE);
		if (kr == KERN_SUCCESS)
			*addr = map_addr;
		return kr;
	}
}

kern_return_t _kernelrpc_mach_vm_deallocate_trap_impl(
				mach_port_name_t target,
				mach_vm_address_t address,
				mach_vm_size_t size
)
{
	int ret;

	if (target != 0 && target != mach_task_self())
	{
		int code = dserver_rpc_mach_vm_deallocate(target, address, size);

		if (code < 0) {
			__simple_printf("mach_vm_deallocate failed (internally): %d\n", code);
			__simple_abort();
		}

		return code;
	}
	else
	{
		// XNU returns KERN_INVALID_ARGUMENT for address overflow, 
		// and allows NULL address if size is 0.
		if (address + size < address)
		{
			return KERN_INVALID_ARGUMENT;
		}

		if (size == (mach_vm_offset_t)0)
		{
			return KERN_SUCCESS;
		}

		ret = munmap((void*)address, size);

		if (ret == -1)
			return KERN_FAILURE;

		return KERN_SUCCESS;
	}
}

// Purgeable memory is never purged here, so it always reports to be nonvolatile, with its contents in place. darlingserver
// gives the same answer for the memory of other tasks.
kern_return_t _kernelrpc_mach_vm_purgable_control_trap_impl(
				mach_port_name_t target,
				mach_vm_address_t address,
				vm_purgable_t control,
				int* state
)
{
	// libsyscall sends a message to the task then
	if (target != 0 && target != mach_task_self())
		return MACH_SEND_INVALID_DEST;

	switch (control) {
		case VM_PURGABLE_SET_STATE:
		case VM_PURGABLE_GET_STATE:
			if (!state)
				return KERN_INVALID_ARGUMENT;
			*state = VM_PURGABLE_NONVOLATILE;
			return KERN_SUCCESS;
		case VM_PURGABLE_PURGE_ALL:
			return KERN_SUCCESS;
		default:
			return KERN_INVALID_ARGUMENT;
	}
}

kern_return_t _kernelrpc_mach_vm_protect_trap_impl(
				mach_port_name_t target,
				mach_vm_address_t address,
				mach_vm_size_t size,
				boolean_t set_maximum,
				vm_prot_t new_protection
)
{
	int prot = 0;
	int ret;

	if (target != 0 && target != mach_task_self())
		return MACH_SEND_INVALID_DEST;

	/* XNU vm_map_protect semantics for the maximum protection
	 * (see mman.c). set_maximum used to be ignored: the requested value was
	 * applied as the current protection and no maximum was kept. */
	// Off unless DARLING_ENFORCE_MAX_PROTECTION is set (see mman.c): then behave as before the table existed.
	const bool enforce = __darling_maxprot_enabled() != 0;
	if (enforce && set_maximum) {
		// VM_PROT_COPY is ignored when setting the maximum, and bits that are no protection are
		// refused (observed on macOS 26.7.3 and 10.14.4).
		if (new_protection & ~(VM_PROT_ALL | VM_PROT_COPY))
			return KERN_INVALID_ARGUMENT;
		if (size == 0)
			return KERN_SUCCESS;
		if (__darling_maxprot_lower(address, size, new_protection & VM_PROT_ALL) != 0)
			return KERN_PROTECTION_FAILURE;
		/* the current protection is lowered to fit the new maximum */
		__darling_maxprot_clamp_current(address, size, new_protection & VM_PROT_ALL);
		return KERN_SUCCESS;
	}

	/* As in XNU's mach_vm_protect(), an empty range succeeds, a range that
	 * wraps around is refused, and the change covers every page the range
	 * touches: the start need not be page aligned (mprotect() refuses an
	 * unaligned start with EINVAL). */
	if (size == 0)
		return KERN_SUCCESS;
	if (address + size < address)
		return KERN_INVALID_ARGUMENT;
	const mach_vm_address_t page_mask = (mach_vm_address_t) vm_page_size - 1;
	const mach_vm_address_t first_page = address & ~page_mask;
	const mach_vm_address_t pages_end = (address + size + page_mask) & ~page_mask;
	if (pages_end < first_page)
		return KERN_INVALID_ARGUMENT;

	/* VM_PROT_COPY asks for a private copy, so the range's maximum becomes
	 * everything again and the new protection may exceed the old maximum. The
	 * cap is dropped before the change (mprotect itself enforces the cap), but
	 * saved first and restored if the change fails, so a failed request keeps
	 * its cap. A plain request must stay within the maximum.
	 * (This does not make the mapping copy-on-write the way XNU does; without
	 * that, VM_PROT_COPY on a read-only shared mapping still differs.) */
	bool copy = enforce && (new_protection & VM_PROT_COPY) != 0;
	struct dc_maxprot_save saved_entries[8];
	int saved_count = 0; /* >=0: entries in saved_entries; -1: too many, use saved_max */
	int saved_max = 0;
	if (copy) {
		saved_count = __darling_maxprot_save(address, size, saved_entries,
		    (int)(sizeof(saved_entries) / sizeof(saved_entries[0])));
		if (saved_count < 0)
			saved_max = __darling_maxprot_get(address, size); /* >8 caps: fall back to the intersection */
		__darling_maxprot_forget(address, size);
	} else if (enforce && !__darling_maxprot_allows(address, size, new_protection & VM_PROT_ALL)) {
		return KERN_PROTECTION_FAILURE;
	}

	if (new_protection & VM_PROT_READ)
		prot |= PROT_READ;
	if (new_protection & VM_PROT_WRITE)
		prot |= PROT_WRITE;
	if (new_protection & VM_PROT_EXECUTE)
		prot |= PROT_EXEC;

	ret = mprotect((void*)first_page, pages_end - first_page, prot);
	if (ret == -1) {
		const int error = errno;
		if (copy) {
			/* restore each subrange's original cap, so a failed COPY leaves
			 * the table exactly as it was */
			if (saved_count >= 0)
				__darling_maxprot_load(saved_entries, saved_count);
			else
				__darling_maxprot_record(address, size, saved_max);
		}
		return error == EACCES ? KERN_PROTECTION_FAILURE : KERN_FAILURE;
	}

	return KERN_SUCCESS;
}

kern_return_t _kernelrpc_mach_vm_map_trap_impl(
				mach_port_name_t target,
				mach_vm_offset_t *address,
				mach_vm_size_t size,
				mach_vm_offset_t mask,
				int flags,
				vm_prot_t cur_protection
)
{
	// like XNU's trap, which maps only into the caller: MACH_SEND_INVALID_DEST sends libsyscall to the MIG path
	if (target != 0 && target != mach_task_self())
		return MACH_SEND_INVALID_DEST;

	void* addr;
	int prot = 0;
	int posix_flags = MAP_ANON | MAP_PRIVATE;

	if (cur_protection & VM_PROT_READ)
		prot |= PROT_READ;
	if (cur_protection & VM_PROT_WRITE)
		prot |= PROT_WRITE;
	if (cur_protection & VM_PROT_EXECUTE)
		prot |= PROT_EXEC;

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
	// XNU fails a fixed request over existing mappings (KERN_NO_SPACE) unless
	// VM_FLAGS_OVERWRITE is given; callers such as libmalloc's nano region probe rely on that.
	const int fixed_no_overwrite =!(flags & VM_FLAGS_ANYWHERE) && !(flags & VM_FLAGS_OVERWRITE);
	if (!(flags & VM_FLAGS_ANYWHERE))
		posix_flags |= fixed_no_overwrite ? MAP_FIXED_NOREPLACE : MAP_FIXED;
	if ((flags >> 24) == VM_MEMORY_REALLOC) {
		// Grow the mapping ending at *address in place. Linux only expands in place
		// when the old range ends at the vma end, and old_addr must be page-aligned.
		addr = (void*)__linux_mremap(((char*)*address) - vm_page_size, vm_page_size, vm_page_size + size, 0, NULL);
		if (addr == MAP_FAILED)
			return KERN_FAILURE;
		// Return here: mremap's result sits one page below *address, so the fixed
		// mapping check below would munmap the grown region and report KERN_NO_SPACE.
		return KERN_SUCCESS;
	}

	// XNU's size, mask and bounds rules (vm_map.c), all checked before anything is mapped.
	const uintptr_t page_mask = vm_page_size - 1;
	if (size == 0 || size > UINT64_MAX - page_mask)
		return KERN_INVALID_ARGUMENT;
	if (size > SIZE_MAX - page_mask)
		return KERN_NO_SPACE;
	const size_t map_size = (size + page_mask) & ~(uint64_t)page_mask;
	// like XNU, everything below uses the start of the page that holds *address
	const mach_vm_offset_t start = *address & ~(mach_vm_offset_t)page_mask;
	if (!(flags & VM_FLAGS_ANYWHERE)) {
		if ((start & mask) != 0)
			return KERN_NO_SPACE;
		// the range must not wrap, nor be cut to 32 bits in a 32-bit process
		if (start > SIZE_MAX - map_size)
			return KERN_INVALID_ADDRESS;
	}

	addr = mmap((void*)(uintptr_t)start, map_size, prot, posix_flags, -1, 0);

	if (addr == MAP_FAILED)
	{
		if ((flags & VM_FLAGS_ANYWHERE) || (fixed_no_overwrite && errno == EEXIST))
			return KERN_NO_SPACE;
		return KERN_FAILURE;
	}
	if (fixed_no_overwrite && (uintptr_t)addr != (uintptr_t)start)
	{
		// Kernels without MAP_FIXED_NOREPLACE treat it as a hint.
		munmap(addr, map_size);
		return KERN_NO_SPACE;
	}
	
	if (mask && ( ((uintptr_t)addr) & mask) != 0)
	{
		uintptr_t q, diff, iaddr;
		
		// Alignment was requested, but we couldn't get it the easy way
		munmap(addr, map_size);
		
		// The mask need not be 2^n - 1. An address with none of the bits of alignment_mask set is
		// at most `slack` above any page aligned one.
		const uint64_t alignment_mask = mask | page_mask;
		const uint64_t slack = alignment_mask - page_mask;
		if (slack > SIZE_MAX - map_size)
			return KERN_NO_SPACE;
		
		iaddr = (uintptr_t)mmap((void*)(uintptr_t)start, map_size + slack, prot, posix_flags, -1, 0);
		if (iaddr == (uintptr_t) MAP_FAILED)
			return KERN_NO_SPACE;
		
		q = (iaddr + (uintptr_t)alignment_mask) & ~(uintptr_t)alignment_mask;
		diff = q - iaddr;
		
		if (diff > 0)
			munmap((void*)iaddr, diff);
		if (slack - diff > 0)
			munmap((void*) (q + map_size), slack - diff);
		
		addr = (void*) q;
	}

	*address = (uintptr_t)addr;
	return KERN_SUCCESS;
}

kern_return_t _kernelrpc_mach_port_allocate_trap_impl(
				mach_port_name_t target,
				mach_port_right_t right,
				mach_port_name_t *name
)
{
	int code;

	// the server puts the new receive right in shared-queue mode only for a task with a region
	if (right == MACH_PORT_RIGHT_RECEIVE)
		mach_sq_prepare();

	code = dserver_rpc_mach_port_allocate(target, right, name);

	if (code < 0) {
		__simple_printf("mach_port_allocate failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}


kern_return_t _kernelrpc_mach_port_destroy_trap_impl(
				mach_port_name_t target,
				mach_port_name_t name
)
{
	int code = dserver_rpc_mach_port_destruct(target, name, 0, 0);

	if (code < 0) {
		__simple_printf("mach_port_destroy failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

kern_return_t _kernelrpc_mach_port_deallocate_trap_impl(
				mach_port_name_t target,
				mach_port_name_t name
)
{
	int code = dserver_rpc_mach_port_deallocate(target, name);

	if (code < 0) {
		__simple_printf("mach_port_deallocate failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

kern_return_t _kernelrpc_mach_port_mod_refs_trap_impl(
				mach_port_name_t target,
				mach_port_name_t name,
				mach_port_right_t right,
				mach_port_delta_t delta
)
{
	int code = dserver_rpc_mach_port_mod_refs(target, name, right, delta);

	if (code < 0) {
		__simple_printf("mach_port_deallocate failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

kern_return_t _kernelrpc_mach_port_move_member_trap_impl(
				mach_port_name_t target,
				mach_port_name_t member,
				mach_port_name_t after
)
{
	int code = dserver_rpc_mach_port_move_member(target, member, after);

	if (code < 0) {
		__simple_printf("mach_port_move_member failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

kern_return_t _kernelrpc_mach_port_insert_right_trap_impl(
				mach_port_name_t target,
				mach_port_name_t name,
				mach_port_name_t poly,
				mach_msg_type_name_t polyPoly
)
{
	int code = dserver_rpc_mach_port_insert_right(target, name, poly, polyPoly);

	if (code < 0) {
		__simple_printf("mach_port_insert_right failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

kern_return_t _kernelrpc_mach_port_insert_member_trap_impl(
				mach_port_name_t target,
				mach_port_name_t name,
				mach_port_name_t pset
)
{
	int code = dserver_rpc_mach_port_insert_member(target, name, pset);

	if (code < 0) {
		__simple_printf("mach_port_insert_member failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

kern_return_t _kernelrpc_mach_port_extract_member_trap_impl(
				mach_port_name_t target,
				mach_port_name_t name,
				mach_port_name_t pset
)
{
	int code = dserver_rpc_mach_port_extract_member(target, name, pset);

	if (code < 0) {
		__simple_printf("mach_port_extract_member failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

kern_return_t _kernelrpc_mach_port_construct_trap_impl(
				mach_port_name_t target,
				mach_port_options_t *options,
				uint64_t context,
				mach_port_name_t *name
)
{
	int code;

	mach_sq_prepare();

	code = dserver_rpc_mach_port_construct(target, options, context, name);

	if (code < 0) {
		__simple_printf("mach_port_construct failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

kern_return_t _kernelrpc_mach_port_destruct_trap_impl(
				mach_port_name_t target,
				mach_port_name_t name,
				mach_port_delta_t srdelta,
				uint64_t guard
)
{
	int code = dserver_rpc_mach_port_destruct(target, name, srdelta, guard);

	if (code < 0) {
		__simple_printf("mach_port_destruct failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

kern_return_t _kernelrpc_mach_port_guard_trap_impl(
				mach_port_name_t target,
				mach_port_name_t name,
				uint64_t guard,
				boolean_t strict
)
{
	int code = dserver_rpc_mach_port_guard(target, name, guard, strict);

	if (code < 0) {
		__simple_printf("mach_port_guard failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

kern_return_t _kernelrpc_mach_port_unguard_trap_impl(
				mach_port_name_t target,
				mach_port_name_t name,
				uint64_t guard
)
{
	int code = dserver_rpc_mach_port_unguard(target, name, guard);

	if (code < 0) {
		__simple_printf("mach_port_unguard failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

kern_return_t thread_get_special_reply_port_impl(void)
{
	unsigned int port_name;
	if (dserver_rpc_thread_get_special_reply_port(&port_name) != 0) {
		port_name = MACH_PORT_NULL;
	}
	return port_name;
};

kern_return_t _kernelrpc_mach_port_request_notification_impl(
	ipc_space_t task,
	mach_port_name_t name,
	mach_msg_id_t msgid,
	mach_port_mscount_t sync,
	mach_port_name_t notify,
	mach_msg_type_name_t notifyPoly,
	mach_port_name_t* previous
)
{
	int code = dserver_rpc_mach_port_request_notification(task, name, msgid, sync, notify, notifyPoly, previous);

	if (code < 0) {
		__simple_printf("mach_port_request_notification failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
};

kern_return_t _kernelrpc_mach_port_get_attributes_impl(
	mach_port_name_t target,
	mach_port_name_t name,
	mach_port_flavor_t flavor,
	mach_port_info_t port_info_out,
	mach_msg_type_number_t* port_info_outCnt
)
{
	int code = dserver_rpc_mach_port_get_attributes(target, name, flavor, port_info_out, port_info_outCnt);

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN
	// the server stores the integers of the port information in its own byte order
	if (code == KERN_SUCCESS && port_info_outCnt != NULL)
		linux_le32_array(port_info_out, *port_info_outCnt);
#endif

	if (code < 0) {
		__simple_printf("mach_port_get_attributes failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
};

kern_return_t _kernelrpc_mach_port_type_impl(
	ipc_space_t task,
	mach_port_name_t name,
	mach_port_type_t* ptype
)
{
	int code = dserver_rpc_mach_port_type(task, name, ptype);

	if (code < 0) {
		__simple_printf("mach_port_type failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
};

kern_return_t macx_swapon_impl(
				uint64_t filename,
				int flags,
				int size,
				int priority)
{
	UNIMPLEMENTED_TRAP();
	return KERN_FAILURE;
}

kern_return_t macx_swapoff_impl(
				uint64_t filename,
				int flags)
{
	UNIMPLEMENTED_TRAP();
	return KERN_FAILURE;
}

kern_return_t macx_triggers_impl(
				int hi_water,
				int low_water,
				int flags,
				mach_port_t alert_port)
{
	UNIMPLEMENTED_TRAP();
	return KERN_FAILURE;
}

kern_return_t macx_backing_store_suspend_impl(
				boolean_t suspend)
{
	UNIMPLEMENTED_TRAP();
	return KERN_FAILURE;
}

kern_return_t macx_backing_store_recovery_impl(
				int pid)
{
	UNIMPLEMENTED_TRAP();
	return KERN_FAILURE;
}

extern void __linux_sched_yield();
boolean_t swtch_pri_impl(int pri)
{
	__linux_sched_yield();
	return 0;
}

boolean_t swtch_impl(void)
{
	__linux_sched_yield();
	return 0;
}

extern int __linux_nanosleep(struct timespec* tv, struct timespec* rem);
#ifndef SWITCH_OPTION_DISPATCH_CONTENTION
#define SWITCH_OPTION_DISPATCH_CONTENTION 3
#define SWITCH_OPTION_OSLOCK_DEPRESS 4
#define SWITCH_OPTION_OSLOCK_WAIT 5
#endif
kern_return_t syscall_thread_switch_impl(
				mach_port_name_t thread_name,
				int option,
				mach_msg_timeout_t option_time)
{
	unsigned long long ns;

	// As in XNU's thread_switch(): the wait options block for option_time
	// (milliseconds, microseconds for DISPATCH_CONTENTION); the others only
	// give up the CPU.
	switch (option) {
	case SWITCH_OPTION_NONE:
	case SWITCH_OPTION_DEPRESS:
	case SWITCH_OPTION_OSLOCK_DEPRESS:
		ns = 0;
		break;
	case SWITCH_OPTION_WAIT:
	case SWITCH_OPTION_OSLOCK_WAIT:
		ns = option_time * 1000000ULL;
		break;
	case SWITCH_OPTION_DISPATCH_CONTENTION:
		ns = option_time * 1000ULL;
		break;
	default:
		return KERN_INVALID_ARGUMENT;
	}

	if (ns == 0) {
		__linux_sched_yield();
	} else {
		struct timespec tv = {
			.tv_sec = ns / 1000000000ULL,
			.tv_nsec = ns % 1000000000ULL
		};
		__linux_nanosleep(&tv, &tv);
	}

	// TODO: we could implement this with yield_to() in LKM
	return KERN_SUCCESS;
}

kern_return_t host_create_mach_voucher_trap_impl(mach_port_name_t host, mach_voucher_attr_raw_recipe_array_t recipes,
	int recipes_size, mach_port_name_t *voucher)
{
	int code = dserver_rpc_host_create_mach_voucher(host, recipes, recipes_size, voucher);
	if (code < 0) {
		__simple_printf("host_create_mach_voucher failed (internally): %d\n", code);
		__simple_abort();
	}
	return code;
}

kern_return_t mach_voucher_extract_attr_recipe_trap_impl(mach_port_name_t voucher, mach_voucher_attr_key_t key,
	mach_voucher_attr_raw_recipe_t recipe, mach_msg_type_number_t *recipe_size)
{
	int code = dserver_rpc_mach_voucher_extract_attr_recipe(voucher, key, recipe, recipe_size);
	if (code < 0) {
		__simple_printf("mach_voucher_extract_attr_recipe failed (internally): %d\n", code);
		__simple_abort();
	}
	return code;
}

mach_port_name_t task_self_trap_impl(void)
{
	unsigned int port_name;
	if (dserver_rpc_task_self_trap(&port_name) != 0) {
		port_name = MACH_PORT_NULL;
	}
	return port_name;
}

/*
 *	Obsolete interfaces.
 */

kern_return_t task_for_pid_impl(
				mach_port_name_t target_tport,
				int pid,
				mach_port_name_t *t)
{
	int code = dserver_rpc_task_for_pid(target_tport, pid, t);

	if (code < 0) {
		__simple_printf("task_for_pid failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

kern_return_t task_name_for_pid_impl(
				mach_port_name_t target_tport,
				int pid,
				mach_port_name_t *tn)
{
	int code = dserver_rpc_task_name_for_pid(target_tport, pid, tn);

	if (code < 0) {
		__simple_printf("task_name_for_pid failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

kern_return_t pid_for_task_impl(
				mach_port_name_t t,
				int *x)
{
	int code = dserver_rpc_pid_for_task(t, x);

	if (code < 0) {
		__simple_printf("pid_for_task failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

kern_return_t mach_generate_activity_id_impl(mach_port_name_t task, int i, uint64_t* id)
{
	// The server's XNU trap validates the count and copies the result to
	// this task, like the other pointer-bearing Mach RPCs.
	int code = dserver_rpc_mach_generate_activity_id(task, i, id);
	if (code < 0) {
		__simple_printf("mach_generate_activity_id failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

mach_port_name_t mk_timer_create_impl(void)
{
	unsigned int port_name;
	if (dserver_rpc_mk_timer_create(&port_name) < 0) {
		port_name = MACH_PORT_NULL;
	}
	return port_name;
}

kern_return_t mk_timer_destroy_impl(mach_port_name_t name)
{
	int code = dserver_rpc_mk_timer_destroy(name);

	if (code < 0) {
		__simple_printf("mk_timer_destroy failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

kern_return_t mk_timer_arm_impl(mach_port_name_t name, uint64_t expire_time)
{
	int code = dserver_rpc_mk_timer_arm(name, darling_mach_to_ns(expire_time));

	if (code < 0) {
		__simple_printf("mk_timer_arm failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}

// The arguments come in the order of <mach/mk_timer.h>: name, flags, expiry time, leeway. The leeway only says
// how late the timer may fire, and the flags only say how urgent it is; the timer fires at its expiry time, which
// is within both. Everything else is as for mk_timer_arm.
kern_return_t mk_timer_arm_leeway_impl(mach_port_name_t name, uint64_t flags, uint64_t expire_time, uint64_t leeway)
{
	return mk_timer_arm_impl(name, expire_time);
}

kern_return_t mk_timer_cancel_impl(mach_port_name_t name, uint64_t *result_time)
{
	int code = dserver_rpc_mk_timer_cancel(name, result_time);

	if (code == KERN_SUCCESS && result_time != NULL)
		*result_time = darling_ns_to_mach(*result_time);

	if (code < 0) {
		__simple_printf("mk_timer_cancel failed (internally): %d\n", code);
		__simple_abort();
	}

	return code;
}
