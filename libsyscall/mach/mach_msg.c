/*
 * Copyright (c) 1999-2013 Apple Inc. All rights reserved.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_START@
 *
 * This file contains Original Code and/or Modifications of Original Code
 * as defined in and that are subject to the Apple Public Source License
 * Version 2.0 (the 'License'). You may not use this file except in
 * compliance with the License. The rights granted to you under the License
 * may not be used to create, or enable the creation or redistribution of,
 * unlawful or unlicensed copies of an Apple operating system, or to
 * circumvent, violate, or enable the circumvention or violation of, any
 * terms of an Apple operating system software license agreement.
 *
 * Please obtain a copy of the License at
 * http://www.opensource.apple.com/apsl/ and read it before using this file.
 *
 * The Original Code and all software distributed under the License are
 * distributed on an 'AS IS' basis, WITHOUT WARRANTY OF ANY KIND, EITHER
 * EXPRESS OR IMPLIED, AND APPLE HEREBY DISCLAIMS ALL SUCH WARRANTIES,
 * INCLUDING WITHOUT LIMITATION, ANY WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE, QUIET ENJOYMENT OR NON-INFRINGEMENT.
 * Please see the License for the specific language governing rights and
 * limitations under the License.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_END@
 */
/*
 * Mach Operating System
 * Copyright (c) 1991,1990,1989 Carnegie Mellon University
 * All Rights Reserved.
 *
 * Permission to use, copy, modify and distribute this software and its
 * documentation is hereby granted, provided that both the copyright
 * notice and this permission notice appear in all copies of the
 * software, derivative works or modified versions, and any portions
 * thereof, and that both notices appear in supporting documentation.
 *
 * CARNEGIE MELLON ALLOWS FREE USE OF THIS SOFTWARE IN ITS "AS IS"
 * CONDITION.  CARNEGIE MELLON DISCLAIMS ANY LIABILITY OF ANY KIND FOR
 * ANY DAMAGES WHATSOEVER RESULTING FROM THE USE OF THIS SOFTWARE.
 *
 * Carnegie Mellon requests users of this software to return to
 *
 *  Software Distribution Coordinator  or  Software.Distribution@CS.CMU.EDU
 *  School of Computer Science
 *  Carnegie Mellon University
 *  Pittsburgh PA 15213-3890
 *
 * any improvements or extensions that they make and grant Carnegie Mellon
 * the rights to redistribute these changes.
 */

#include <stdlib.h>
#include <mach/mach.h>
#include <mach/boolean.h>
#include <mach/kern_return.h>
#include <mach/message.h>
#include <mach/mig_errors.h>
#include <mach/mach_vm.h>
#include <mach/vm_statistics.h>
#include <TargetConditionals.h>
#ifndef DARLING_HOST_XNU
#include <darling/emulation/xnu_syscall/mach/impl/mach_traps.h>
#endif

extern int proc_importance_assertion_begin_with_msg(mach_msg_header_t * msg, mach_msg_trailer_t * trailer, uint64_t * assertion_handlep);
extern int proc_importance_assertion_complete(uint64_t assertion_handle);

#define MACH_MSG_TRAP(msg, opt, ssize, rsize, rname, to, not) \
	 mach_msg_trap((msg), (opt), (ssize), (rsize), (rname), (to), (not))

#define LIBMACH_OPTIONS (MACH_SEND_INTERRUPT|MACH_RCV_INTERRUPT)

#ifdef DARLING_HOST_XNU

/*
 * A current XNU kills a send through the legacy traps in native programs, so every send of this library goes
 * through mach_msg2_trap (trap -47, macOS 13 and newer). The other architectures have no stub for it.
 */
#if !defined(__LP64__) && !defined(__arm64__)
#error "DARLING_HOST_XNU needs mach_msg2_trap"
#endif

/* the packed words hold the first value of their name in the low half */
#define MSG2_WORD(lo, hi) ((uint64_t)(uint32_t)(hi) << 32 | (uint32_t)(lo))
#define MSG2_LOW_HALF 0xffffffffull

extern mach_msg_return_t mach_msg2_trap(
	void *data,
	mach_msg_option64_t option64,
	uint64_t msgh_bits_and_send_size,
	uint64_t msgh_remote_and_local_port,
	uint64_t msgh_voucher_and_id,
	uint64_t desc_count_and_rcv_name,
	uint64_t rcv_size_and_priority,
	uint64_t timeout);

/*
 * Calls the trap and restarts it after an interruption that the caller did not ask to see. A finite timeout starts
 * again, as in Apple's library. Static, like mach_msg2_classic below, so that the flat namespace cannot bind these
 * calls to another library's function.
 */
static mach_msg_return_t
mach_msg2_restart(
	void *data,
	mach_msg_option64_t option64,
	uint64_t msgh_bits_and_send_size,
	uint64_t msgh_remote_and_local_port,
	uint64_t msgh_voucher_and_id,
	uint64_t desc_count_and_rcv_name,
	uint64_t rcv_size_and_priority,
	uint64_t timeout)
{
	mach_msg_option_t option = (mach_msg_option_t)(uint32_t)option64;
	mach_msg_return_t mr;

	option64 &= ~(mach_msg_option64_t)LIBMACH_OPTIONS;
	mr = mach_msg2_trap(data, option64, msgh_bits_and_send_size, msgh_remote_and_local_port, msgh_voucher_and_id,
	    desc_count_and_rcv_name, rcv_size_and_priority, timeout);

	/*
	 * QUIRK: an interrupted send leaves the message pseudo-received in the send buffer: the header dispositions
	 * changed and the rights are back in this task. Repeating with the same registers, as the published
	 * mach_msg2_internal does, copies the rights once more each time: 6 interruptions took the send references from
	 * 1 to 7 and left 6 send-once rights (black-box observation on macOS 26.1, tier 2). So the header words are read
	 * from the buffer again. A header-only mach_msg2_internal send with NULL data has no buffer to read and still
	 * leaks like that; no caller in Darling makes one. Test: darling tests/host-xnu/msg-smoke.c, case e.
	 */
	if ((option & MACH_SEND_INTERRUPT) == 0) {
		while (mr == MACH_SEND_INTERRUPTED) {
			const mach_msg_header_t *msg = data;

			if (option64 & MACH64_MSG_VECTOR) {
				msg = (const mach_msg_header_t *)(uintptr_t)((const mach_msg_vector_t *)data)->msgv_data;
			}
			if (msg != NULL) {
				msgh_bits_and_send_size = MSG2_WORD(msg->msgh_bits, msgh_bits_and_send_size >> 32);
				msgh_remote_and_local_port = MSG2_WORD(msg->msgh_remote_port, msg->msgh_local_port);
				msgh_voucher_and_id = MSG2_WORD(msg->msgh_voucher_port, msg->msgh_id);
			}
			mr = mach_msg2_trap(data, option64, msgh_bits_and_send_size, msgh_remote_and_local_port,
			    msgh_voucher_and_id, desc_count_and_rcv_name, rcv_size_and_priority, timeout);
		}
	}

	if ((option & MACH_RCV_INTERRUPT) == 0) {
		while (mr == MACH_RCV_INTERRUPTED) {
			/* the message is out: only the receive is left */
			if (option64 & MACH_SEND_MSG) {
				option64 &= ~(mach_msg_option64_t)(MACH_SEND_MSG | MACH_RCV_SYNC_WAIT);
			}
			msgh_bits_and_send_size &= MSG2_LOW_HALF;
			mr = mach_msg2_trap(data, option64, msgh_bits_and_send_size, msgh_remote_and_local_port,
			    msgh_voucher_and_id, desc_count_and_rcv_name, rcv_size_and_priority, timeout);
		}
	}

	return mr;
}

/*
 * mach_msg and mach_msg_overwrite over mach_msg2_trap, packing the words as Apple's published libsyscall does; unlike
 * it, no auxiliary data is sent or received.
 */
static mach_msg_return_t
mach_msg2_classic(mach_msg_header_t *msg, mach_msg_option_t option, mach_msg_size_t send_size,
	mach_msg_size_t rcv_size, mach_port_name_t rcv_name, mach_msg_timeout_t timeout,
	mach_port_name_t notify, mach_msg_header_t *rcv_msg)
{
	/*
	 * QUIRK: the trap kills a send that does not name one class of destination. MACH64_SEND_ANY is accepted for every
	 * destination, so there is no need to ask what the port is; it also gives up the kernel's check that the
	 * destination is of the expected kind. Apple's published libsyscall/mach/mach_msg.c (xnu-12377.1.9,
	 * mach_msg_overwrite) uses it for old simulators. That it passes for every destination: XNU osfmk/ipc/ipc_policy.c,
	 * and black-box observation on macOS 26.1, tier 2. Test: darling tests/host-xnu/msg-smoke.c, cases a and b.
	 * The cast through uint32_t keeps bit 31 of the options from spreading into the 64-bit flags (case l).
	 */
	mach_msg_option64_t option64 = (uint32_t)option | MACH64_SEND_ANY;
	mach_msg_bits_t bits = 0;
	mach_port_t remote = MACH_PORT_NULL, local = MACH_PORT_NULL;
	mach_port_name_t voucher = MACH_PORT_NULL;
	mach_msg_id_t id = 0;
	mach_msg_size_t desc_count = 0;
	mach_msg_priority_t priority = 0;
	mach_msg_vector_t vector;
	void *data = msg;

	if (option & MACH_SEND_MSG) {
		bits = msg->msgh_bits;
		remote = msg->msgh_remote_port;
		local = msg->msgh_local_port;
		voucher = msg->msgh_voucher_port;
		id = msg->msgh_id;
		if ((bits & MACH_MSGH_BITS_COMPLEX) && send_size >= sizeof(mach_msg_base_t)) {
			desc_count = ((mach_msg_base_t *)msg)->body.msgh_descriptor_count;
		}
		priority = notify;
	} else if (option & MACH_RCV_SYNC_WAIT) {
		/* a receive only call passes the sync-send port in the remote port's place */
		remote = notify;
	}

	/* a separate receive buffer needs the vector form, which takes counts where the sizes were */
	if (rcv_msg != NULL && (option & MACH_RCV_MSG)) {
		vector.msgv_data = (option & MACH_SEND_MSG) ? (mach_vm_address_t)(uintptr_t)msg : 0;
		vector.msgv_rcv_addr = (mach_vm_address_t)(uintptr_t)rcv_msg;
		vector.msgv_send_size = send_size;
		vector.msgv_rcv_size = rcv_size;
		option64 |= MACH64_MSG_VECTOR;
		data = &vector;
		send_size = 1;
		rcv_size = 1;
	}

	/*
	 * QUIRK: for MACH_RCV_SYNC_WAIT on a port that is not a special reply port, mach_msg2_trap returns
	 * MACH_RCV_INVALID_NOTIFY in these cases where the legacy trap does not: a send and receive, after its message has
	 * gone out, and a receive only with MACH_SEND_SYNC_OVERRIDE or MACH_SEND_OVERRIDE and a notify port. Apple's
	 * library packs the same words, so it is kept (black-box observation on macOS 26.1, tier 2). Test: darling
	 * tests/host-xnu/msg-smoke.c, case j.
	 */
	return mach_msg2_restart(data, option64, MSG2_WORD(bits, send_size), MSG2_WORD(remote, local),
	    MSG2_WORD(voucher, id), MSG2_WORD(desc_count, rcv_name), MSG2_WORD(rcv_size, priority), timeout);
}

mach_msg_return_t
mach_msg(mach_msg_header_t *msg, mach_msg_option_t option, mach_msg_size_t send_size, mach_msg_size_t rcv_size,
	mach_port_t rcv_name, mach_msg_timeout_t timeout, mach_port_t notify)
{
	return mach_msg2_classic(msg, option, send_size, rcv_size, rcv_name, timeout, notify, NULL);
}

/* The scatter list in rcv_msg is not supported: rcv_scatter_size is ignored */
mach_msg_return_t
mach_msg_overwrite(mach_msg_header_t *msg, mach_msg_option_t option, mach_msg_size_t send_size,
	mach_msg_size_t rcv_limit, mach_port_t rcv_name, mach_msg_timeout_t timeout, mach_port_t notify,
	mach_msg_header_t *rcv_msg, __unused mach_msg_size_t rcv_scatter_size)
{
	return mach_msg2_classic(msg, option, send_size, rcv_limit, rcv_name, timeout, notify, rcv_msg);
}

/* The caller's words and destination class go to the kernel as they are: a second class would be fatal */
mach_msg_return_t
mach_msg2_internal(
	void *data,
	mach_msg_option64_t option64,
	uint64_t msgh_bits_and_send_size,
	uint64_t msgh_remote_and_local_port,
	uint64_t msgh_voucher_and_id,
	uint64_t desc_count_and_rcv_name,
	uint64_t rcv_size_and_priority,
	uint64_t timeout)
{
	return mach_msg2_restart(data, option64, msgh_bits_and_send_size, msgh_remote_and_local_port,
	    msgh_voucher_and_id, desc_count_and_rcv_name, rcv_size_and_priority, timeout);
}

#else /* DARLING_HOST_XNU */

/*
 *	Routine:	mach_msg
 *	Purpose:
 *		Send and/or receive a message.  If the message operation
 *		is interrupted, and the user did not request an indication
 *		of that fact, then restart the appropriate parts of the
 *              operation.
 */
mach_msg_return_t
mach_msg(msg, option, send_size, rcv_size, rcv_name, timeout, notify)
mach_msg_header_t *msg;
mach_msg_option_t option;
mach_msg_size_t send_size;
mach_msg_size_t rcv_size;
mach_port_t rcv_name;
mach_msg_timeout_t timeout;
mach_port_t notify;
{
	mach_msg_return_t mr;

	/*
	 * Consider the following cases:
	 *	1) Errors in pseudo-receive (eg, MACH_SEND_INTERRUPTED
	 *	plus special bits).
	 *	2) Use of MACH_SEND_INTERRUPT/MACH_RCV_INTERRUPT options.
	 *	3) RPC calls with interruptions in one/both halves.
	 *
	 * We refrain from passing the option bits that we implement
	 * to the kernel.  This prevents their presence from inhibiting
	 * the kernel's fast paths (when it checks the option value).
	 */

	mr = MACH_MSG_TRAP(msg, option & ~LIBMACH_OPTIONS,
	    send_size, rcv_size, rcv_name,
	    timeout, notify);
	if (mr == MACH_MSG_SUCCESS) {
		return MACH_MSG_SUCCESS;
	}

	if ((option & MACH_SEND_INTERRUPT) == 0) {
		while (mr == MACH_SEND_INTERRUPTED) {
			mr = MACH_MSG_TRAP(msg,
			    option & ~LIBMACH_OPTIONS,
			    send_size, rcv_size, rcv_name,
			    timeout, notify);
		}
	}

	if ((option & MACH_RCV_INTERRUPT) == 0) {
		while (mr == MACH_RCV_INTERRUPTED) {
			mr = MACH_MSG_TRAP(msg,
			    option & ~(LIBMACH_OPTIONS | MACH_SEND_MSG),
			    0, rcv_size, rcv_name,
			    timeout, notify);
		}
	}

	return mr;
}

/*
 *	Routine:	mach_msg_overwrite
 *	Purpose:
 *		Send and/or receive a message.  If the message operation
 *		is interrupted, and the user did not request an indication
 *		of that fact, then restart the appropriate parts of the
 *              operation.
 *
 *		Distinct send and receive buffers may be specified.  If
 *		no separate receive buffer is specified, the msg parameter
 *		will be used for both send and receive operations.
 *
 *		In addition to a distinct receive buffer, that buffer may
 *		already contain scatter control information to direct the
 *		receiving of the message.
 */
mach_msg_return_t
mach_msg_overwrite(msg, option, send_size, rcv_limit, rcv_name, timeout,
    notify, rcv_msg, rcv_scatter_size)
mach_msg_header_t *msg;
mach_msg_option_t option;
mach_msg_size_t send_size;
mach_msg_size_t rcv_limit;
mach_port_t rcv_name;
mach_msg_timeout_t timeout;
mach_port_t notify;
mach_msg_header_t *rcv_msg;
mach_msg_size_t rcv_scatter_size;
{
	mach_msg_return_t mr;

	/*
	 * Consider the following cases:
	 *	1) Errors in pseudo-receive (eg, MACH_SEND_INTERRUPTED
	 *	plus special bits).
	 *	2) Use of MACH_SEND_INTERRUPT/MACH_RCV_INTERRUPT options.
	 *	3) RPC calls with interruptions in one/both halves.
	 *
	 * We refrain from passing the option bits that we implement
	 * to the kernel.  This prevents their presence from inhibiting
	 * the kernel's fast paths (when it checks the option value).
	 */

	mr = mach_msg_overwrite_trap(msg, option & ~LIBMACH_OPTIONS,
	    send_size, rcv_limit, rcv_name,
	    timeout, notify, rcv_msg, rcv_scatter_size);
	if (mr == MACH_MSG_SUCCESS) {
		return MACH_MSG_SUCCESS;
	}

	if ((option & MACH_SEND_INTERRUPT) == 0) {
		while (mr == MACH_SEND_INTERRUPTED) {
			mr = mach_msg_overwrite_trap(msg,
			    option & ~LIBMACH_OPTIONS,
			    send_size, rcv_limit, rcv_name,
			    timeout, notify, rcv_msg, rcv_scatter_size);
		}
	}

	if ((option & MACH_RCV_INTERRUPT) == 0) {
		while (mr == MACH_RCV_INTERRUPTED) {
			mr = mach_msg_overwrite_trap(msg,
			    option & ~(LIBMACH_OPTIONS | MACH_SEND_MSG),
			    0, rcv_limit, rcv_name,
			    timeout, notify, rcv_msg, rcv_scatter_size);
		}
	}

	return mr;
}


/*
 *	Routine:	mach_msg2_internal
 *	Purpose:
 *		The mach_msg2 trap has no Darling counterpart, so rebuild the
 *		message mach_msg_overwrite takes from the register-packed
 *		arguments (layout and error codes follow mach_msg2_trap in XNU's
 *		osfmk/ipc/mach_msg.c, documented at mach_msg2_internal in
 *		mach/message.h) and send and receive it through that.
 */
#define MSG2_STACK_SIZE 1024
/* XNU's IPC_KMSG_MAX_BODY_SPACE (osfmk/ipc/ipc_policy.h): the largest message body it accepts */
#define MSG2_MAX_BODY_SPACE ((64 * 1024 * 1024 * 3) / 4 - MAX_TRAILER_SIZE)
#define MSG2_AUX_HEADER_SIZE 8
#define MSG2_MAX_AUX_SIZE 1024

/* a failure of the send half: a MACH_SEND_* code, with any MACH_MSG_* bits of the pseudo-receive */
static boolean_t
mach_msg2_send_error(mach_msg_return_t mr)
{
	return ((mr & ~MACH_MSG_MASK) & 0xfffff000) == (MACH_SEND_IN_PROGRESS & 0xfffff000);
}

/*
 * Whether a send changed the copy it was given: the header built from the registers (and, in a complex message, the
 * descriptor count), followed by the rest of the caller's message.
 */
static boolean_t
mach_msg2_rewritten(const mach_msg_header_t *copy, const void *msg, mach_msg_size_t send_size, mach_msg_bits_t bits,
	uint64_t remote_and_local, uint64_t voucher_and_id)
{
	mach_msg_size_t skip = sizeof(mach_msg_header_t);

	if (copy->msgh_bits != bits || copy->msgh_size != send_size ||
	    copy->msgh_remote_port != (mach_port_t)remote_and_local ||
	    copy->msgh_local_port != (mach_port_t)(remote_and_local >> 32) ||
	    copy->msgh_voucher_port != (mach_port_name_t)voucher_and_id ||
	    copy->msgh_id != (mach_msg_id_t)(voucher_and_id >> 32)) {
		return TRUE;
	}
	if (bits & MACH_MSGH_BITS_COMPLEX) {
		/* the count is the same in the copy as before the send: a send never changes it */
		skip = sizeof(mach_msg_base_t);
	}
	return __builtin_memcmp((const char *)copy + skip, (const char *)msg + skip, send_size - skip) != 0;
}

static mach_msg_return_t
mach_msg2_overwrite(mach_msg_header_t *msg, mach_msg_option_t option, mach_msg_size_t send_size,
	mach_msg_size_t rcv_size, mach_port_name_t rcv_name, mach_msg_timeout_t timeout,
	mach_port_name_t notify, mach_msg_header_t *rcv_msg, struct darling_mach_msg_auxiliary auxiliary)
{
	if (!auxiliary.send_size && !auxiliary.receive_vector) {
		return mach_msg_overwrite(msg, option, send_size, rcv_size, rcv_name, timeout, notify, rcv_msg, 0);
	}

	mach_msg_return_t mr;
	do {
		mr = mach_msg_overwrite_aux_trap_impl(msg, option & ~LIBMACH_OPTIONS, send_size,
		    rcv_size, rcv_name, timeout, notify, rcv_msg, &auxiliary);
	} while ((option & MACH_SEND_INTERRUPT) == 0 && mr == MACH_SEND_INTERRUPTED);

	while ((option & MACH_RCV_INTERRUPT) == 0 && mr == MACH_RCV_INTERRUPTED) {
		auxiliary.send = NULL;
		auxiliary.send_size = 0;
		mr = mach_msg_overwrite_aux_trap_impl(msg, option & ~(LIBMACH_OPTIONS | MACH_SEND_MSG),
		    0, rcv_size, rcv_name, timeout, notify, rcv_msg, &auxiliary);
	}
	return mr;
}


mach_msg_return_t
mach_msg2_internal(
	void *data,
	mach_msg_option64_t option64,
	uint64_t msgh_bits_and_send_size,
	uint64_t msgh_remote_and_local_port,
	uint64_t msgh_voucher_and_id,
	uint64_t desc_count_and_rcv_name,
	uint64_t rcv_size_and_priority,
	uint64_t timeout)
{
	/* each packed word holds the first value of its name in the low half and the second in the high half */
	mach_msg_option_t option = (mach_msg_option_t)(uint32_t)option64;
	boolean_t sending = (option & MACH_SEND_MSG) != 0;
	boolean_t receiving = (option & MACH_RCV_MSG) != 0;
	mach_msg_bits_t bits = (mach_msg_bits_t)msgh_bits_and_send_size;
	mach_msg_size_t send_size = (mach_msg_size_t)(msgh_bits_and_send_size >> 32);
	mach_msg_size_t rcv_size = (mach_msg_size_t)rcv_size_and_priority;
	mach_msg_priority_t priority = (mach_msg_priority_t)(rcv_size_and_priority >> 32);
	mach_port_name_t rcv_name = (mach_port_name_t)(desc_count_and_rcv_name >> 32);
	mach_port_t remote = (mach_port_t)msgh_remote_and_local_port;
	/* XNU casts the 64-bit timeout to 32 bits */
	mach_msg_timeout_t timeout32 = (mach_msg_timeout_t)timeout;
	void *msg = data;
	void *rcv_buf = data;
	mach_msg_return_t rcv_err = MACH_MSG_SUCCESS;
	mach_msg_return_t mr;
	struct darling_mach_msg_auxiliary auxiliary = {0};

	if (option64 & MACH64_MSG_VECTOR) {
		/*
		 * data is an array of MAX(send count, receive count) vectors, at most two (message, auxiliary data).
		 * The send count is the high half of the first word and the receive count the low half of the
		 * last.
		 */
		mach_msg_size_t snd_count = send_size;
		mach_msg_size_t rcv_count = rcv_size;
		mach_msg_size_t count = snd_count > rcv_count ? snd_count : rcv_count;
		const mach_msg_vector_t *vec = (const mach_msg_vector_t *)data;

		if (count > 2) {
			return sending ? MACH_SEND_INVALID_DATA : MACH_RCV_INVALID_ARGUMENTS;
		}
		if (count == 0) {
			return sending ? MACH_SEND_MSG_TOO_SMALL : MACH_RCV_INVALID_ARGUMENTS;
		}
		if (vec == NULL) {
			return sending ? MACH_SEND_INVALID_DATA : MACH_RCV_INVALID_ARGUMENTS;
		}

		msg = (void *)(uintptr_t)vec[0].msgv_data;
		if (sending) {
			if (snd_count == 0) {
				return MACH_SEND_MSG_TOO_SMALL;
			}
			if (msg == NULL) {
				return MACH_SEND_INVALID_DATA;
			}
			send_size = vec[0].msgv_send_size;
			if (snd_count == 2 && vec[1].msgv_send_size != 0) {
				auxiliary.send = (void *)(uintptr_t)vec[1].msgv_data;
				auxiliary.send_size = vec[1].msgv_send_size;
				if (auxiliary.send == NULL) {
					return MACH_SEND_INVALID_DATA;
				}
				if (auxiliary.send_size < MSG2_AUX_HEADER_SIZE) {
					return MACH_SEND_AUX_TOO_SMALL;
				}
				if (auxiliary.send_size > MSG2_MAX_AUX_SIZE) {
					return MACH_SEND_AUX_TOO_LARGE;
				}
			}
		}
		if (receiving) {
			/*
			 * XNU validates only the send arguments before sending and the receive vector after the send, so
			 * these errors are returned once the message has gone out. A supplied receive buffer for
			 * auxiliary data must fit at least the empty header.
			 */
			auxiliary.receive_vector = TRUE;
			if (rcv_count == 0) {
				rcv_err = MACH_RCV_INVALID_ARGUMENTS;
			} else if (rcv_count == 2) {
				auxiliary.receive = (void *)(uintptr_t)(vec[1].msgv_rcv_addr ?
				    vec[1].msgv_rcv_addr : vec[1].msgv_data);
				auxiliary.receive_size = vec[1].msgv_rcv_size;
				if (!auxiliary.receive || auxiliary.receive_size < MSG2_AUX_HEADER_SIZE) {
					rcv_err = MACH_RCV_INVALID_ARGUMENTS;
				}
			}
			rcv_buf = vec[0].msgv_rcv_addr != 0 ? (void *)(uintptr_t)vec[0].msgv_rcv_addr : msg;
			rcv_size = vec[0].msgv_rcv_size;
		} else {
			rcv_size = 0;
		}
	}

	if (sending) {
		boolean_t complex = (bits & MACH_MSGH_BITS_COMPLEX) != 0;
		mach_msg_size_t desc_count = (mach_msg_size_t)desc_count_and_rcv_name;
		mach_msg_size_t overhead = complex ? sizeof(mach_msg_base_t) : sizeof(mach_msg_header_t);
		char stack_buf[MSG2_STACK_SIZE] __attribute__((aligned(8)));
		mach_vm_address_t heap_buf = 0;
		mach_msg_header_t *hdr;

		/*
		 * QUIRK: a message that is only a header may be sent with no data pointer, since all of its
		 * header fields travel in registers; a longer message needs its bytes and without them is
		 * MACH_SEND_INVALID_DATA. Evidence: black-box observation on macOS 26.7.3 (tier 2), a header
		 * only send with NULL data succeeds. Test: darling/tests/mach-msg2.c ("a send with no data").
		 */
		if (msg == NULL && send_size != sizeof(mach_msg_header_t)) {
			return MACH_SEND_INVALID_DATA;
		}
		if (send_size < overhead || (send_size & 3)) {
			return MACH_SEND_MSG_TOO_SMALL;
		}
		if (send_size > MSG2_MAX_BODY_SPACE) {
			return MACH_SEND_TOO_LARGE;
		}
		if (complex) {
			/* the descriptors must fit in the message (a user descriptor is at least as large as the base one) */
			if (desc_count > (send_size - sizeof(mach_msg_base_t)) / sizeof(mach_msg_type_descriptor_t)) {
				return MACH_SEND_MSG_TOO_SMALL;
			}
		} else if (desc_count != 0) {
			/* mach_msg2_trap: a simple message cannot carry descriptors */
			return MACH_SEND_TOO_LARGE;
		}

		if (send_size <= sizeof(stack_buf)) {
			hdr = (mach_msg_header_t *)stack_buf;
		} else if (mach_vm_allocate(mach_task_self(), &heap_buf, send_size, VM_FLAGS_ANYWHERE) == KERN_SUCCESS) {
			hdr = (mach_msg_header_t *)(uintptr_t)heap_buf;
		} else {
			return MACH_SEND_NO_BUFFER;
		}

		/* the message in the caller's buffer starts with its header, but the header fields travel in registers */
		if (msg != NULL) {
			__builtin_memcpy(hdr, msg, send_size);
		}
		hdr->msgh_bits = bits;
		hdr->msgh_size = send_size;
		hdr->msgh_remote_port = remote;
		hdr->msgh_local_port = (mach_port_t)(msgh_remote_and_local_port >> 32);
		hdr->msgh_voucher_port = (mach_port_name_t)msgh_voucher_and_id;
		hdr->msgh_id = (mach_msg_id_t)(msgh_voucher_and_id >> 32);
		if (complex) {
			((mach_msg_base_t *)hdr)->body.msgh_descriptor_count = desc_count;
		}

		/* a bad receive vector does not stop the send: send alone, then report the receive error */
		if (rcv_err) {
			auxiliary.receive_vector = FALSE;
			auxiliary.receive = NULL;
			auxiliary.receive_size = 0;
		}
		mr = mach_msg2_overwrite(hdr, rcv_err ? (option & ~MACH_RCV_MSG) : option, send_size, rcv_size,
		    rcv_name, timeout32, priority, rcv_buf, auxiliary);
		if (mr == MACH_MSG_SUCCESS) {
			mr = rcv_err;
		}

		/*
		 * A send that fails after its rights were copied in (it timed out, or was interrupted) leaves the
		 * message pseudo-received in the copy: the header dispositions are what the rights became, and the
		 * rights the message moved are back in this task, possibly under new names. mach_msg2_trap writes that
		 * message to the caller's buffer, which the caller may send again. A send refused before the copyin
		 * leaves the copy as it was built, and the caller's buffer is not written.
		 */
		if (msg != NULL && mach_msg2_send_error(mr) &&
		    mach_msg2_rewritten(hdr, msg, send_size, bits, msgh_remote_and_local_port, msgh_voucher_and_id)) {
			__builtin_memcpy(msg, hdr, send_size);
		}

		if (heap_buf != 0) {
			mach_vm_deallocate(mach_task_self(), heap_buf, send_size);
		}
		return mr;
	}

	if (rcv_err != MACH_MSG_SUCCESS) {
		return rcv_err;
	}

	/* receive only: the notify argument of mach_msg is the sync-send port, which mach_msg2 takes from msgh_remote_port */
	return mach_msg2_overwrite(rcv_buf, option, 0, rcv_size, rcv_name, timeout32,
	           (option & MACH_RCV_SYNC_WAIT) ? remote : MACH_PORT_NULL, rcv_buf, auxiliary);
}
#endif /* DARLING_HOST_XNU */

mach_msg_return_t
mach_msg_send(mach_msg_header_t *msg)
{
	return mach_msg(msg, MACH_SEND_MSG,
	           msg->msgh_size, 0, MACH_PORT_NULL,
	           MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
}

mach_msg_return_t
mach_msg_receive(mach_msg_header_t *msg)
{
	return mach_msg(msg, MACH_RCV_MSG,
	           0, msg->msgh_size, msg->msgh_local_port,
	           MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
}


static void
mach_msg_destroy_port(mach_port_t port, mach_msg_type_name_t type)
{
	if (MACH_PORT_VALID(port)) {
		switch (type) {
		case MACH_MSG_TYPE_MOVE_SEND:
		case MACH_MSG_TYPE_MOVE_SEND_ONCE:
			/* destroy the send/send-once right */
			(void) mach_port_deallocate(mach_task_self_, port);
			break;

		case MACH_MSG_TYPE_MOVE_RECEIVE:
			/* destroy the receive right */
			(void) mach_port_mod_refs(mach_task_self_, port,
			    MACH_PORT_RIGHT_RECEIVE, -1);
			break;

		case MACH_MSG_TYPE_MAKE_SEND:
			/* create a send right and then destroy it */
			(void) mach_port_insert_right(mach_task_self_, port,
			    port, MACH_MSG_TYPE_MAKE_SEND);
			(void) mach_port_deallocate(mach_task_self_, port);
			break;

		case MACH_MSG_TYPE_MAKE_SEND_ONCE:
			/* create a send-once right and then destroy it */
			(void) mach_port_extract_right(mach_task_self_, port,
			    MACH_MSG_TYPE_MAKE_SEND_ONCE,
			    &port, &type);
			(void) mach_port_deallocate(mach_task_self_, port);
			break;
		}
	}
}

static void
mach_msg_destroy_memory(vm_offset_t addr, vm_size_t size)
{
	if (size != 0) {
		(void) vm_deallocate(mach_task_self_, addr, size);
	}
}


/*
 *	Routine:	mach_msg_destroy
 *	Purpose:
 *		mach_msg_destroy is useful in two contexts.
 *
 *		First, it can deallocate all port rights and
 *		out-of-line memory in a received message.
 *		When a server receives a request it doesn't want,
 *		it needs this functionality.
 *
 *		Second, it can mimic the side-effects of a msg-send
 *		operation.  The effect is as if the message were sent
 *		and then destroyed inside the kernel.  When a server
 *		can't send a reply (because the client died),
 *		it needs this functionality.
 */
void
mach_msg_destroy(mach_msg_header_t *msg)
{
	mach_msg_bits_t mbits = msg->msgh_bits;

	/*
	 *	The msgh_local_port field doesn't hold a port right.
	 *	The receive operation consumes the destination port right.
	 */

	mach_msg_destroy_port(msg->msgh_remote_port, MACH_MSGH_BITS_REMOTE(mbits));
	mach_msg_destroy_port(msg->msgh_voucher_port, MACH_MSGH_BITS_VOUCHER(mbits));

	if (mbits & MACH_MSGH_BITS_COMPLEX) {
		mach_msg_base_t         *base;
		mach_msg_type_number_t  count, i;
		mach_msg_descriptor_t   *daddr;

		base = (mach_msg_base_t *) msg;
		count = base->body.msgh_descriptor_count;

		daddr = (mach_msg_descriptor_t *) (base + 1);
		for (i = 0; i < count; i++) {
			switch (daddr->type.type) {
			case MACH_MSG_PORT_DESCRIPTOR: {
				mach_msg_port_descriptor_t *dsc;

				/*
				 * Destroy port rights carried in the message
				 */
				dsc = &daddr->port;
				mach_msg_destroy_port(dsc->name, dsc->disposition);
				daddr = (mach_msg_descriptor_t *)(dsc + 1);
				break;
			}

			case MACH_MSG_OOL_DESCRIPTOR: {
				mach_msg_ool_descriptor_t *dsc;

				/*
				 * Destroy memory carried in the message
				 */
				dsc = &daddr->out_of_line;
				if (dsc->deallocate) {
					mach_msg_destroy_memory((vm_offset_t)dsc->address,
					    dsc->size);
				}
				daddr = (mach_msg_descriptor_t *)(dsc + 1);
				break;
			}

			case MACH_MSG_OOL_VOLATILE_DESCRIPTOR: {
				mach_msg_ool_descriptor_t *dsc;

				/*
				 * Just skip it.
				 */
				dsc = &daddr->out_of_line;
				daddr = (mach_msg_descriptor_t *)(dsc + 1);
				break;
			}

			case MACH_MSG_OOL_PORTS_DESCRIPTOR: {
				mach_port_t                         *ports;
				mach_msg_ool_ports_descriptor_t     *dsc;
				mach_msg_type_number_t              j;

				/*
				 * Destroy port rights carried in the message
				 */
				dsc = &daddr->ool_ports;
				ports = (mach_port_t *) dsc->address;
				for (j = 0; j < dsc->count; j++, ports++) {
					mach_msg_destroy_port(*ports, dsc->disposition);
				}

				/*
				 * Destroy memory carried in the message
				 */
				if (dsc->deallocate) {
					mach_msg_destroy_memory((vm_offset_t)dsc->address,
					    dsc->count * sizeof(mach_port_t));
				}
				daddr = (mach_msg_descriptor_t *)(dsc + 1);
				break;
			}

			case MACH_MSG_GUARDED_PORT_DESCRIPTOR: {
				mach_msg_guarded_port_descriptor_t *dsc;
				mach_msg_guard_flags_t flags;
				/*
				 * Destroy port right carried in the message
				 */
				dsc = &daddr->guarded_port;
				flags = dsc->flags;
				if ((flags & MACH_MSG_GUARD_FLAGS_UNGUARDED_ON_SEND) == 0) {
					/* Need to unguard before destroying the port */
					mach_port_unguard(mach_task_self_, dsc->name, (uint64_t)dsc->context);
				}
				mach_msg_destroy_port(dsc->name, dsc->disposition);
				daddr = (mach_msg_descriptor_t *)(dsc + 1);
				break;
			}
			}
		}
	}
}

static inline boolean_t
mach_msg_server_is_recoverable_send_error(kern_return_t kr)
{
	switch (kr) {
	case MACH_SEND_INVALID_DEST:
	case MACH_SEND_TIMED_OUT:
	case MACH_SEND_INTERRUPTED:
		return TRUE;
	default:
		/*
		 * Other errors mean that the message may have been partially destroyed
		 * by the kernel, and these can't be recovered and may leak resources.
		 */
		return FALSE;
	}
}

static kern_return_t
mach_msg_server_mig_return_code(mig_reply_error_t *reply)
{
	/*
	 * If the message is complex, it is assumed that the reply was successful,
	 * as the RetCode is where the count of out of line descriptors is.
	 *
	 * If not, we read RetCode.
	 */
	if (reply->Head.msgh_bits & MACH_MSGH_BITS_COMPLEX) {
		return KERN_SUCCESS;
	}
	return reply->RetCode;
}

static void
mach_msg_server_consume_unsent_message(mach_msg_header_t *hdr)
{
	/* mach_msg_destroy doesn't handle the local port */
	mach_port_t port = hdr->msgh_local_port;
	if (MACH_PORT_VALID(port)) {
		switch (MACH_MSGH_BITS_LOCAL(hdr->msgh_bits)) {
		case MACH_MSG_TYPE_MOVE_SEND:
		case MACH_MSG_TYPE_MOVE_SEND_ONCE:
			/* destroy the send/send-once right */
			(void) mach_port_deallocate(mach_task_self_, port);
			hdr->msgh_local_port = MACH_PORT_NULL;
			break;
		}
	}
	mach_msg_destroy(hdr);
}

/*
 *	Routine:	mach_msg_server_once
 *	Purpose:
 *		A simple generic server function.  It allows more flexibility
 *		than mach_msg_server by processing only one message request
 *		and then returning to the user.  Note that more in the way
 *              of error codes are returned to the user; specifically, any
 *              failing error from mach_msg calls will be returned
 *		(though errors from the demux routine or the routine it
 *		calls will not be).
 */
mach_msg_return_t
mach_msg_server_once(
	boolean_t (*demux)(mach_msg_header_t *, mach_msg_header_t *),
	mach_msg_size_t max_size,
	mach_port_t rcv_name,
	mach_msg_options_t options)
{
	mig_reply_error_t *bufRequest, *bufReply;
	mach_msg_size_t request_size;
	mach_msg_size_t request_alloc;
	mach_msg_size_t trailer_alloc;
	mach_msg_size_t reply_alloc;
	mach_msg_return_t mr;
	kern_return_t kr;
	mach_port_t self = mach_task_self_;
	voucher_mach_msg_state_t old_state = VOUCHER_MACH_MSG_STATE_UNCHANGED;

	options &= ~(MACH_SEND_MSG | MACH_RCV_MSG | MACH_RCV_VOUCHER);

	trailer_alloc = REQUESTED_TRAILER_SIZE(options);
	request_alloc = (mach_msg_size_t)round_page(max_size + trailer_alloc);

	request_size = (options & MACH_RCV_LARGE) ?
	    request_alloc : max_size + trailer_alloc;

	reply_alloc = (mach_msg_size_t)round_page((options & MACH_SEND_TRAILER) ?
	    (max_size + MAX_TRAILER_SIZE) :
	    max_size);

	kr = vm_allocate(self,
	    (vm_address_t *)&bufReply,
	    reply_alloc,
	    VM_MAKE_TAG(VM_MEMORY_MACH_MSG) | TRUE);
	if (kr != KERN_SUCCESS) {
		return kr;
	}

	for (;;) {
		mach_msg_size_t new_request_alloc;

		kr = vm_allocate(self,
		    (vm_address_t *)&bufRequest,
		    request_alloc,
		    VM_MAKE_TAG(VM_MEMORY_MACH_MSG) | TRUE);
		if (kr != KERN_SUCCESS) {
			vm_deallocate(self,
			    (vm_address_t)bufReply,
			    reply_alloc);
			return kr;
		}

		mr = mach_msg(&bufRequest->Head, MACH_RCV_MSG | MACH_RCV_VOUCHER | options,
		    0, request_size, rcv_name,
		    MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);

		if (!((mr == MACH_RCV_TOO_LARGE) && (options & MACH_RCV_LARGE))) {
			break;
		}

		new_request_alloc = (mach_msg_size_t)round_page(bufRequest->Head.msgh_size +
		    trailer_alloc);
		vm_deallocate(self,
		    (vm_address_t) bufRequest,
		    request_alloc);
		request_size = request_alloc = new_request_alloc;
	}

	if (mr == MACH_MSG_SUCCESS) {
		/* we have a request message */

		old_state = voucher_mach_msg_adopt(&bufRequest->Head);

		(void) (*demux)(&bufRequest->Head, &bufReply->Head);

		switch (mach_msg_server_mig_return_code(bufReply)) {
		case KERN_SUCCESS:
			break;
		case MIG_NO_REPLY:
			bufReply->Head.msgh_remote_port = MACH_PORT_NULL;
			break;
		default:
			/*
			 * destroy the request - but not the reply port
			 * (MIG moved it into the bufReply).
			 */
			bufRequest->Head.msgh_remote_port = MACH_PORT_NULL;
			mach_msg_destroy(&bufRequest->Head);
		}

		/*
		 *	We don't want to block indefinitely because the client
		 *	isn't receiving messages from the reply port.
		 *	If we have a send-once right for the reply port, then
		 *	this isn't a concern because the send won't block.
		 *	If we have a send right, we need to use MACH_SEND_TIMEOUT.
		 *	To avoid falling off the kernel's fast RPC path unnecessarily,
		 *	we only supply MACH_SEND_TIMEOUT when absolutely necessary.
		 */
		if (bufReply->Head.msgh_remote_port != MACH_PORT_NULL) {
			mr = mach_msg(&bufReply->Head,
			    (MACH_MSGH_BITS_REMOTE(bufReply->Head.msgh_bits) ==
			    MACH_MSG_TYPE_MOVE_SEND_ONCE) ?
			    MACH_SEND_MSG | options :
			    MACH_SEND_MSG | MACH_SEND_TIMEOUT | options,
			    bufReply->Head.msgh_size, 0, MACH_PORT_NULL,
			    MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);

			if (mach_msg_server_is_recoverable_send_error(mr)) {
				mach_msg_server_consume_unsent_message(&bufReply->Head);
				mr = MACH_MSG_SUCCESS;
			}
		}
	}

	voucher_mach_msg_revert(old_state);

	(void)vm_deallocate(self,
	    (vm_address_t) bufRequest,
	    request_alloc);
	(void)vm_deallocate(self,
	    (vm_address_t) bufReply,
	    reply_alloc);
	return mr;
}

/*
 *	Routine:	mach_msg_server
 *	Purpose:
 *		A simple generic server function.  Note that changes here
 *              should be considered for duplication above.
 */
mach_msg_return_t
mach_msg_server(
	boolean_t (*demux)(mach_msg_header_t *, mach_msg_header_t *),
	mach_msg_size_t max_size,
	mach_port_t rcv_name,
	mach_msg_options_t options)
{
	mig_reply_error_t *bufRequest, *bufReply;
	mach_msg_size_t request_size;
	mach_msg_size_t new_request_alloc;
	mach_msg_size_t request_alloc;
	mach_msg_size_t trailer_alloc;
	mach_msg_size_t reply_alloc;
	mach_msg_return_t mr;
	kern_return_t kr;
	mach_port_t self = mach_task_self_;
	voucher_mach_msg_state_t old_state = VOUCHER_MACH_MSG_STATE_UNCHANGED;
	boolean_t buffers_swapped = FALSE;

	options &= ~(MACH_SEND_MSG | MACH_RCV_MSG | MACH_RCV_VOUCHER);

	reply_alloc = (mach_msg_size_t)round_page((options & MACH_SEND_TRAILER) ?
	    (max_size + MAX_TRAILER_SIZE) : max_size);

	kr = vm_allocate(self,
	    (vm_address_t *)&bufReply,
	    reply_alloc,
	    VM_MAKE_TAG(VM_MEMORY_MACH_MSG) | TRUE);
	if (kr != KERN_SUCCESS) {
		return kr;
	}

	request_alloc = 0;
	trailer_alloc = REQUESTED_TRAILER_SIZE(options);
	new_request_alloc = (mach_msg_size_t)round_page(max_size + trailer_alloc);

	request_size = (options & MACH_RCV_LARGE) ?
	    new_request_alloc : max_size + trailer_alloc;

	for (;;) {
		if (request_alloc < new_request_alloc) {
			request_alloc = new_request_alloc;
			kr = vm_allocate(self,
			    (vm_address_t *)&bufRequest,
			    request_alloc,
			    VM_MAKE_TAG(VM_MEMORY_MACH_MSG) | TRUE);
			if (kr != KERN_SUCCESS) {
				vm_deallocate(self,
				    (vm_address_t)bufReply,
				    reply_alloc);
				return kr;
			}
		}

		mr = mach_msg(&bufRequest->Head, MACH_RCV_MSG | MACH_RCV_VOUCHER | options,
		    0, request_size, rcv_name,
		    MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);

		while (mr == MACH_MSG_SUCCESS) {
			/* we have another request message */

			buffers_swapped = FALSE;
			old_state = voucher_mach_msg_adopt(&bufRequest->Head);
			bufReply->Head = (mach_msg_header_t){};

			(void) (*demux)(&bufRequest->Head, &bufReply->Head);

			switch (mach_msg_server_mig_return_code(bufReply)) {
			case KERN_SUCCESS:
				break;
			case MIG_NO_REPLY:
				bufReply->Head.msgh_remote_port = MACH_PORT_NULL;
				break;
			default:
				/*
				 * destroy the request - but not the reply port
				 * (MIG moved it into the bufReply).
				 */
				bufRequest->Head.msgh_remote_port = MACH_PORT_NULL;
				mach_msg_destroy(&bufRequest->Head);
			}

			/*
			 * We don't want to block indefinitely because the client
			 * isn't receiving messages from the reply port.
			 * If we have a send-once right for the reply port, then
			 * this isn't a concern because the send won't block.
			 * If we have a send right, we need to use MACH_SEND_TIMEOUT.
			 * To avoid falling off the kernel's fast RPC path,
			 * we only supply MACH_SEND_TIMEOUT when absolutely necessary.
			 */
			if (bufReply->Head.msgh_remote_port != MACH_PORT_NULL) {
				if (request_alloc == reply_alloc) {
					mig_reply_error_t *bufTemp;

					mr = mach_msg(
						&bufReply->Head,
						(MACH_MSGH_BITS_REMOTE(bufReply->Head.msgh_bits) ==
						MACH_MSG_TYPE_MOVE_SEND_ONCE) ?
						MACH_SEND_MSG | MACH_RCV_MSG | MACH_RCV_TIMEOUT | MACH_RCV_VOUCHER | options :
						MACH_SEND_MSG | MACH_RCV_MSG | MACH_SEND_TIMEOUT | MACH_RCV_TIMEOUT | MACH_RCV_VOUCHER | options,
						bufReply->Head.msgh_size, request_size, rcv_name,
						MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);

					/* swap request and reply */
					bufTemp = bufRequest;
					bufRequest = bufReply;
					bufReply = bufTemp;
					buffers_swapped = TRUE;
				} else {
					mr = mach_msg_overwrite(
						&bufReply->Head,
						(MACH_MSGH_BITS_REMOTE(bufReply->Head.msgh_bits) ==
						MACH_MSG_TYPE_MOVE_SEND_ONCE) ?
						MACH_SEND_MSG | MACH_RCV_MSG | MACH_RCV_TIMEOUT | MACH_RCV_VOUCHER | options :
						MACH_SEND_MSG | MACH_RCV_MSG | MACH_SEND_TIMEOUT | MACH_RCV_TIMEOUT | MACH_RCV_VOUCHER | options,
						bufReply->Head.msgh_size, request_size, rcv_name,
						MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL,
						&bufRequest->Head, 0);
				}

				/*
				 * Need to destroy the reply msg in case if there was a send timeout or
				 * invalid destination. The reply msg would be swapped with request msg
				 * if buffers_swapped is true, thus destroy request msg instead of
				 * reply msg in such cases.
				 */
				if (mach_msg_server_is_recoverable_send_error(mr)) {
					if (buffers_swapped) {
						mach_msg_server_consume_unsent_message(&bufRequest->Head);
					} else {
						mach_msg_server_consume_unsent_message(&bufReply->Head);
					}
				} else if (mr != MACH_RCV_TIMED_OUT) {
					voucher_mach_msg_revert(old_state);
					old_state = VOUCHER_MACH_MSG_STATE_UNCHANGED;

					continue;
				}
			}
			voucher_mach_msg_revert(old_state);
			old_state = VOUCHER_MACH_MSG_STATE_UNCHANGED;

			mr = mach_msg(&bufRequest->Head, MACH_RCV_MSG | MACH_RCV_VOUCHER | options,
			    0, request_size, rcv_name,
			    MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
		} /* while (mr == MACH_MSG_SUCCESS) */

		if ((mr == MACH_RCV_TOO_LARGE) && (options & MACH_RCV_LARGE)) {
			new_request_alloc = (mach_msg_size_t)round_page(bufRequest->Head.msgh_size +
			    trailer_alloc);
			request_size = new_request_alloc;
			vm_deallocate(self,
			    (vm_address_t) bufRequest,
			    request_alloc);
			continue;
		}

		break;
	} /* for(;;) */

	(void)vm_deallocate(self,
	    (vm_address_t) bufRequest,
	    request_alloc);
	(void)vm_deallocate(self,
	    (vm_address_t) bufReply,
	    reply_alloc);
	return mr;
}

/*
 *	Routine:	mach_msg_server_importance
 *	Purpose:
 *		A simple generic server function which handles importance
 *              promotion assertions for adaptive daemons.
 */
mach_msg_return_t
mach_msg_server_importance(
	boolean_t (*demux)(mach_msg_header_t *, mach_msg_header_t *),
	mach_msg_size_t max_size,
	mach_port_t rcv_name,
	mach_msg_options_t options)
{
	return mach_msg_server(demux, max_size, rcv_name, options);
}

kern_return_t
mach_voucher_deallocate(
	mach_voucher_t  voucher)
{
	return mach_port_deallocate(mach_task_self(), voucher);
}

#undef mach_msg_priority_is_pthread_priority
int
mach_msg_priority_is_pthread_priority(mach_msg_priority_t pri)
{
	return mach_msg_priority_is_pthread_priority_inline(pri);
}

#undef mach_msg_priority_encode
mach_msg_priority_t
mach_msg_priority_encode(mach_msg_qos_t override_qos, mach_msg_qos_t qos, int relpri)
{
	return mach_msg_priority_encode_inline(override_qos, qos, relpri);
}

#undef mach_msg_priority_overide_qos
mach_msg_qos_t
mach_msg_priority_overide_qos(mach_msg_priority_t pri)
{
	return mach_msg_priority_overide_qos_inline(pri);
}

#undef mach_msg_priority_qos
mach_msg_qos_t
mach_msg_priority_qos(mach_msg_priority_t pri)
{
	return mach_msg_priority_qos_inline(pri);
}

#undef mach_msg_priority_relpri
int
mach_msg_priority_relpri(mach_msg_priority_t pri)
{
	return mach_msg_priority_relpri_inline(pri);
}
