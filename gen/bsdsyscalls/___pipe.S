/*
 * Copyright (c) 1999-2007 Apple Inc. All rights reserved.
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
/* Copyright (c) 1992 NeXT Computer, Inc.  All rights reserved. */

#include "SYS.h"

#if defined(__i386__)

PSEUDO_INT(___pipe, pipe, 0)
	movl	4(%esp),%ecx
	movl	%eax,(%ecx)
	movl	%edx,4(%ecx)
	xorl	%eax,%eax
	ret

#elif defined(__x86_64__)

PSEUDO(___pipe, pipe, 0, cerror_nocancel)
	movl	%eax, (%rdi)
	movl	%edx, 4(%rdi)
	xorl	%eax, %eax
	ret
	UNWIND_EPILOGUE

#elif defined(__arm__)

MI_ENTRY_POINT(___pipe)
	mov		r3,r0              // save fildes across syscall
	SYSCALL_NONAME(pipe, 0, cerror_nocancel)
	str     r0, [r3, #0]
	str     r1, [r3, #4]
	mov		r0,#0
	bx		lr

#elif defined(__arm64__)

MI_ENTRY_POINT(___pipe)
#if defined(DARLING) && !defined(DARLING_HOST_XNU)
	// Darling's DO_SYSCALL expands to `bl __darling_bsd_syscall`, which clobbers
	// caller-saved regs (x9..x18). Native macOS uses `svc` (preserves all GPRs),
	// so the upstream code stashes the FD array in x9 across the syscall. On
	// darling we must use a callee-saved register (x19) and save it on the stack.
	stp		x19, x20, [sp, #-16]!
	mov		x19, x0				// Stash FD array (callee-saved)
	SYSCALL_NONAME(pipe, 0, cerror_nocancel)
	stp		w0, w1, [x19]		// Save results
	mov		x0, #0				// Success
	ldp		x19, x20, [sp], #16
	ret
#else
	mov		x9, x0				// Stash FD array
	SYSCALL_NONAME(pipe, 0, cerror_nocancel)
	stp		w0, w1, [x9]		// Save results
	mov		x0, #0				// Success
	ret							// Done
#endif

#elif defined(__ppc__)

// pipe returns the two descriptors in r3 and r4; the array address waits below the stack pointer (the
// red zone of the ppc ABI) across the call, which is a leaf stub
MI_ENTRY_POINT(___pipe)
	stw	r3, -4(r1)
	UNIX_SYSCALL_NONAME(pipe, 0, cerror_nocancel)
	lwz	r12, -4(r1)
	stw	r3, 0(r12)
	stw	r4, 4(r12)
	li	r3, 0
	blr

#else
#error Unsupported architecture
#endif
#if defined(__arm64__)
	.globl	_pipe
	.set	_pipe, ___pipe
#endif

#if defined(__i386__)
	.globl	_pipe
	.set	_pipe, ___pipe
#endif

#if defined(__x86_64__)
	.globl	_pipe
	.set	_pipe, ___pipe
#endif

#if defined(__ppc__)
	.globl	_pipe
	.set	_pipe, ___pipe
#endif

