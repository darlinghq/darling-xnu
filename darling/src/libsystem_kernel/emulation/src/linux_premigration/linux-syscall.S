.text

#if defined(__ppc__)
// linux_syscall() converts some arguments first (common/linux_abi.c)
#define _linux_syscall _linux_syscall_direct
#endif

.globl _linux_syscall
.private_extern _linux_syscall

#if defined(__aarch64__) || defined(__arm64__)
.p2align 2
#endif
_linux_syscall:

#if defined(__x86_64__)

	movl	8(%rsp), %eax
	movq	%rcx, %r10
	syscall
	ret

#elif defined(__i386__)

	// The syscalls that change how signals are handled may belong to the loader, which then keeps
	// the handlers itself (see __linux_signal_syscall).
	mov		28(%esp), %eax
	cmp		$174, %eax	// rt_sigaction
	je		1f
	cmp		$175, %eax	// rt_sigprocmask
	je		1f
	cmp		$186, %eax	// sigaltstack
	jne		___linux_syscall_kernel
1:
	jmp		___linux_signal_syscall

// The same, always to the kernel.
.globl ___linux_syscall_kernel
.private_extern ___linux_syscall_kernel
___linux_syscall_kernel:

	// With 32in64, we cannot use sysenter, because our process doesn't have a 32-bit VDSO mapped
	// and sysenter needs that for returning to user space.

	// eax, ecx and edx are caller saved, the rest is calee saved
	push	%ebx
	push	%esi
	push	%edi
	push	%ebp

	mov		20(%esp), %ebx
	mov		24(%esp), %ecx
	mov		28(%esp), %edx
	mov		32(%esp), %esi
	mov		36(%esp), %edi
	mov		40(%esp), %ebp
	mov		44(%esp), %eax

	int		$0x80

	pop		%ebp
	pop		%edi
	pop		%esi
	pop		%ebx
	ret

#elif 0 //defined(__i386__)

	push	%ebp
	push	%ebx
	push	%esi
	push	%edi
	call	1f
1:
	pop		%ebp
	addl	$(2f-1b), %ebp
	push	%ebp
	push	%ecx
	push	%edx
	movl	28+28(%esp), %eax
	movl	4+28(%esp), %ebx
	movl	8+28(%esp), %ecx
	movl	12+28(%esp), %edx
	movl	16+28(%esp), %esi
	movl	20+28(%esp), %edi
	push	%ebp
	movl	24+28(%esp), %ebp
	movl	%ebp, -4(%esp)
	movl	%esp, %ebp
	sysenter
2:
	pop %edi
	pop %esi
	pop %ebx
	pop %ebp
	ret

#elif defined(__aarch64__)

	// ARM64 Linux syscall convention:
	// syscall number in x8, arguments in x0-x5, return value in x0
	// In the C calling convention, the 7th argument (syscall number) is in x6
	mov  x8, x6
	svc  #0
	ret

#elif defined(__ppc__)

	// mldr's ppc backend takes the i386 Linux system calls (in little-endian) through "sc 1", the Darling-private
	// system call: the number in r0 and the arguments in r3-r8. In the C calling convention, the arguments are in
	// r3-r8 already, and the number (the 7th argument) is in r9.
	mr r0, r9
	.long 0x44000022
	blr

#else

#	error Missing assembly!

#endif
