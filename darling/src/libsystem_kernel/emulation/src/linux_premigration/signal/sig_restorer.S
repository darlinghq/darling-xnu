.text
.globl _sig_restorer
.private_extern _sig_restorer

#ifdef __x86_64__
_sig_restorer:
	movl $15, %eax
	syscall

#elif defined(__i386__)

_sig_restorer:
	movl $173, %eax
	int $0x80

#elif defined(__aarch64__)

.p2align 2
_sig_restorer:
	mov x8, #139
	svc #0

#elif defined(__ppc__)

// rt_sigreturn of the i386 Linux ABI, through the ppc backend's Darling-private system call
.align 2
_sig_restorer:
	li r0, 173
	.long 0x44000022
#endif
