.text
.globl __darling_mach_syscall
.private_extern __darling_mach_syscall

#if defined(__x86_64__)

__darling_mach_syscall:
	cmpl	$0, %eax
	jnl		Lpositive
	negl	%eax
Lpositive:
Lentry_hook:
	.space 13, 0x90
	movq    ___mach_syscall_table@GOTPCREL(%rip), %r10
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
.std_ret:
Lexit_hook:
	.space 13, 0x90
	ret
.no_sys:
	movq	%rax, %rdi
	call	___unknown_mach_syscall
	jmp .std_ret

.section        __DATA,__data
.globl __darling_mach_syscall_entry
.globl __darling_mach_syscall_exit
__darling_mach_syscall_entry:
	.quad Lentry_hook
__darling_mach_syscall_exit:
	.quad Lexit_hook

#elif defined(__i386__)

// The arguments are copied after the stack space for them is reserved: the area below the stack
// pointer is not ours, a signal frame can be built there at any instruction (a handler that
// interrupted the copy would overwrite the arguments already stored).
#define copy_arg(off) \
	movl	8+56+off(%esp), %ecx ;\
	movl	%ecx, off(%esp)

__darling_mach_syscall:
	cmpl	$0, %eax
	jnl		Lpositive
	negl	%eax
Lpositive:
Lentry_hook:
	.space 7, 0x90
	calll	1f
1:
	popl	%ecx
2:
	movl	L___mach_syscall_table$non_lazy_ptr-1b(%ecx), %ecx
	andl	$0xffff, %eax // Because there is some extra stuff in upper bytes we don't need
	movl	(%ecx,%eax,4), %eax
	test	%eax, %eax
	jz		.no_sys
	subl	$56, %esp
	// Copy arguments
	copy_arg(0)
	copy_arg(4)
	copy_arg(8)
	copy_arg(12)
	copy_arg(16)
	copy_arg(20)
	copy_arg(24)
	copy_arg(28)
	copy_arg(32)
	copy_arg(36)
	copy_arg(40)
	copy_arg(44)
	copy_arg(48)
	copy_arg(52)

	call	*%eax
	addl	$56, %esp
.std_ret:
Lexit_hook:
	.space 7, 0x90
	ret
.no_sys:
	pushl	%ecx
	call	___unknown_mach_syscall
	addl	$4, %esp
	jmp .std_ret

	.section        __IMPORT,__pointers,non_lazy_symbol_pointers
L___mach_syscall_table$non_lazy_ptr:
	.indirect_symbol        ___mach_syscall_table
	.long   0

.section        __DATA,__data
.globl __darling_mach_syscall_entry
.globl __darling_mach_syscall_exit
__darling_mach_syscall_entry:
	.long Lentry_hook
__darling_mach_syscall_exit:
	.long Lexit_hook


.subsections_via_symbols

#elif defined(__aarch64__)

__darling_mach_syscall:
	// Save fp/lr around the blr; otherwise ret returns to itself.
	stp  x29, x30, [sp, #-16]!
	mov  x29, sp
	cmp  x16, #0
	b.ge Lpositive
	neg  x16, x16
Lpositive:
Lentry_hook:
	// NOP sled for xtrace hook
	nop
	nop
	nop
	nop
	adrp x9, ___mach_syscall_table@GOTPAGE
	ldr  x9, [x9, ___mach_syscall_table@GOTPAGEOFF]
	ldr  x9, [x9, x16, lsl #3]    // table[trap_nr * 8]
	cbz  x9, .no_sys
	blr  x9                        // call handler, args already in x0-x7
.std_ret:
Lexit_hook:
	nop
	nop
	nop
	nop
	ldp  x29, x30, [sp], #16
	ret
.no_sys:
	mov  x0, x16
	bl   ___unknown_mach_syscall
	b    .std_ret

.section        __DATA,__data
.globl __darling_mach_syscall_entry
.globl __darling_mach_syscall_exit
__darling_mach_syscall_entry:
	.quad Lentry_hook
__darling_mach_syscall_exit:
	.quad Lexit_hook

#elif defined(__ppc__)

#include <darling/emulation/xnu_syscall/ppc_dispatch.h>

// The trap stubs branch here (osfmk/mach/ppc/syscall_sw.h) with the negated trap number in r0
__darling_mach_syscall:
	neg r12, r0
	cmpwi r0, 0
	bge+ 4f
	mr r0, r12
4:
	PPC_DISPATCH_HOOKED(___mach_syscall_table, 128, ___unknown_mach_syscall,
		PPC_DISPATCH_HOOK(Lentry_hook), PPC_DISPATCH_HOOK(Lexit_hook))

	PPC_DISPATCH_TABLE_POINTER(___mach_syscall_table)

// Where libxtrace writes its hooks
.section        __DATA,__data
.globl __darling_mach_syscall_entry
.globl __darling_mach_syscall_exit
__darling_mach_syscall_entry:
	.long Lentry_hook
__darling_mach_syscall_exit:
	.long Lexit_hook

#else
#	error Missing assembly
#endif
