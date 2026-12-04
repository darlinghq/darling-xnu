/*
 * Copyright (C) 2026 Lubos Dolezel
 *
 * STUBS: the entries through which the ppc slice of libsystem_kernel reaches the host kernel.
 *
 * Nothing translates a Darwin system call to Linux for ppc yet (the x86 and arm64 slices do that in
 * emulation/), so every entry here fails with the "function not implemented" error of the kind of
 * call it stands for. This file is the one place to replace once the translation layer exists:
 * the BSD system call stubs (bsdsyscalls/), which call __darling_bsd_syscall, need nothing else.
 *
 *   __darling_bsd_syscall(r0 = number, r3.. = arguments)
 *       returns the result in r3, or -errno (Darwin errno values, -4095..-1) on failure
 *   __darling_machdep_syscall(r0 = number, r3.. = arguments)
 *       the same convention for the machine dependent calls
 *   __darling_mach_syscall(r0 = trap number, r3.. = arguments)
 *       returns a kern_return_t in r3
 *   __linux_syscall(r3 = Linux number, r4..r9 = arguments)
 *       a raw Linux system call: returns the result, or -errno (Linux errno values) on failure
 *
 * None of them touches r11, in which the BSD stubs keep their return address.
 */
#include <architecture/ppc/mode_independent_asm.h>

#define DARWIN_ENOSYS   78
#define LINUX_ENOSYS    38
#define KERN_NOT_SUPPORTED 46

MI_ENTRY_POINT(__darling_bsd_syscall)
	li	r3, -DARWIN_ENOSYS
	blr

MI_ENTRY_POINT(__darling_machdep_syscall)
	li	r3, -DARWIN_ENOSYS
	blr

MI_ENTRY_POINT(__darling_mach_syscall)
	li	r3, KERN_NOT_SUPPORTED
	blr

MI_ENTRY_POINT(__linux_syscall)
	li	r3, -LINUX_ENOSYS
	blr
