#if defined(__x86_64__)

.macro xtrace_hook name
	.text
	.globl _\name
	_\name\():
		.space 13, 0x90
		ret
.endm

#elif defined(__i386__)

.macro xtrace_hook name
	.text
	.globl _\name
	_\name\():
		.space 6, 0x90
		ret
.endm

#elif defined(__aarch64__) || defined(__arm64__)

.macro xtrace_hook name
	.text
	.globl _\name
	.p2align 2
	_\name\():
		nop
		nop
		nop
		nop
		ret
.endm

#elif defined(__ppc__)

.macro xtrace_hook name
	.text
	.globl _$0
	.align 2
	_$0:
		nop
		nop
		nop
		nop
		blr
.endm

#else

#error Missing xtrace hook dummy function macro for this architecture

#endif

// void _xtrace_thread_exit(void);
xtrace_hook _xtrace_thread_exit

// void _xtrace_execve_inject(const char*** envp_ptr);
xtrace_hook _xtrace_execve_inject

// void _xtrace_postfork_child(void);
xtrace_hook _xtrace_postfork_child
