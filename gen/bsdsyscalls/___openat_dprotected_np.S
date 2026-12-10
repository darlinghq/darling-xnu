/* Copyright (C) 2026 Lubos Dolezel */

#define __SYSCALL_32BIT_ARG_BYTES 28
#include "SYS.h"

#ifndef SYS_openat_dprotected_np
#error "SYS_openat_dprotected_np is required"
#endif

#if defined(__arm64__)
MI_ENTRY_POINT(___openat_dprotected_np)
SYSCALL_NONAME(openat_dprotected_np, 7, cerror_nocancel)
ret
#elif defined(__i386__) || defined(__x86_64__) || defined(__ppc__)
__SYSCALL2(___openat_dprotected_np, openat_dprotected_np, 7, cerror_nocancel)
#endif
