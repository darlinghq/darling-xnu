/*
 * Copyright (C) 2026 Lubos Dolezel
 *
 * The Mach trap stubs of the 32-bit PowerPC slice of libsystem_kernel. A trap is a call of
 * __darling_mach_syscall with the trap number in r0 and the arguments of the C calling convention in
 * r3 and up (see ppc/darling_syscall_stubs.S in libsystem_kernel); the stub does not touch the link
 * register, so the call returns straight to the caller of the trap function.
 */
#ifdef	PRIVATE

#ifndef	_MACH_PPC_SYSCALL_SW_H_
#define _MACH_PPC_SYSCALL_SW_H_

#if defined(__ppc__) && !defined(KERNEL)

#include <architecture/ppc/mode_independent_asm.h>

#define kernel_trap(trap_name,trap_number,number_args) \
	MI_ENTRY_POINT(_##trap_name)	@\
	li	r0, trap_number		@\
	b	__darling_mach_syscall

#endif /* defined(__ppc__) && !defined(KERNEL) */

#endif /* _MACH_PPC_SYSCALL_SW_H_ */

#endif /* PRIVATE */
