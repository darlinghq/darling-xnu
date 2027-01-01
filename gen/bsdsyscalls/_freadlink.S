#define __SYSCALL_32BIT_ARG_BYTES 12
#include "SYS.h"

#ifndef SYS_freadlink
#error "SYS_freadlink not defined. The header files libsyscall is building against do not match syscalls.master."
#endif

#if defined(__arm64__)
MI_ENTRY_POINT(_freadlink)
ZERO_EXTEND(2)
SYSCALL_NONAME(freadlink, 3, cerror_nocancel)
ret
#else
#if defined(__arm64__) || defined(__i386__) || defined(__x86_64__) || defined(__ppc__)
__SYSCALL2(_freadlink, freadlink, 3, cerror_nocancel)
#endif

#endif
