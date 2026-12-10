.text
.globl __darling_machdep_syscall
.private_extern __darling_machdep_syscall

#if defined(__x86_64__)

__darling_machdep_syscall:
	movq    ___machdep_syscall_table@GOTPCREL(%rip), %r10
	andq	$0xff, %rax
	movq	(%r10,%rax,8), %r10
	test	%r10, %r10
	jz		.no_sys
	# Re-push possible 7th and 8th arg
	movq	24(%rsp), %r11
	pushq	%r11
	movq	24(%rsp), %r11
	pushq	%r11
	call	*%r10
	addq	$16, %rsp
	ret
.no_sys:
	movq	%rax, %rdi
	call	___unknown_syscall_machdep
	ret

#elif defined(__i386__)

// The arguments are copied after the stack space for them is reserved: the area below the stack
// pointer is not ours, a signal frame can be built there at any instruction (a handler that
// interrupted the copy would overwrite the arguments already stored).
#define copy_arg(off) \
	movl	8+24+off(%esp), %ecx ;\
	movl	%ecx, off(%esp)

__darling_machdep_syscall:
	calll	1f
1:
	popl	%ecx
2:
	movl	L___machdep_syscall_table$non_lazy_ptr-1b(%ecx), %ecx
	andl	$0xffff, %eax // Because there is some extra stuff in upper bytes we don't need
	movl	(%ecx,%eax,4), %ecx
	test	%ecx, %ecx
	jz		.no_sys // with the trap number still in %eax
	movl	%ecx, %eax
	subl	$24, %esp
	// Copy arguments
	copy_arg(0)
	copy_arg(4)
	copy_arg(8)
	copy_arg(12)
	copy_arg(16)
	copy_arg(20)
	call	*%eax
	addl	$24, %esp
	ret
.no_sys:
	pushl	%eax // the trap number
	call	___unknown_syscall_machdep
	addl	$4, %esp
	ret

	.section        __IMPORT,__pointers,non_lazy_symbol_pointers
L___machdep_syscall_table$non_lazy_ptr:
	.indirect_symbol        ___machdep_syscall_table
	.long   0

.subsections_via_symbols

#elif defined(__aarch64__)

__darling_machdep_syscall:
	// Save fp/lr — we make a function call (blr x9) and then RET back to caller.
	stp  x29, x30, [sp, #-16]!
	mov  x29, sp
	and  x16, x16, #0xff
	adrp x9, ___machdep_syscall_table@GOTPAGE
	ldr  x9, [x9, ___machdep_syscall_table@GOTPAGEOFF]
	ldr  x9, [x9, x16, lsl #3]    // table[syscall_nr * 8]
	cbz  x9, .no_sys
	blr  x9                        // call handler, args already in x0-x7
.std_ret:
	ldp  x29, x30, [sp], #16
	ret
.no_sys:
	mov  x0, x16
	bl   ___unknown_syscall_machdep
	b    .std_ret

#elif defined(__ppc__)

#include <darling/emulation/xnu_syscall/ppc_dispatch.h>

__darling_machdep_syscall:
	PPC_DISPATCH(___machdep_syscall_table, 10, ___unknown_syscall_machdep)

	PPC_DISPATCH_TABLE_POINTER(___machdep_syscall_table)

#else
#	error Missing assembly
#endif
