/*
 * Copyright (c) 2008 Apple Computer, Inc. All rights reserved.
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

#ifndef __PPC_MCONTEXT_H_
#define __PPC_MCONTEXT_H_

#include <sys/cdefs.h> /* __DARWIN_UNIX03 */
#include <sys/appleapiopts.h>
#include <mach/machine/_structs.h>

#ifndef _STRUCT_MCONTEXT
#if __DARWIN_UNIX03
#define _STRUCT_MCONTEXT        struct __darwin_mcontext
_STRUCT_MCONTEXT
{
	_STRUCT_PPC_EXCEPTION_STATE     __es;
	_STRUCT_PPC_THREAD_STATE        __ss;
	_STRUCT_PPC_FLOAT_STATE         __fs;
	_STRUCT_PPC_VECTOR_STATE        __vs;
};
#else /* !__DARWIN_UNIX03 */
#define _STRUCT_MCONTEXT        struct mcontext
_STRUCT_MCONTEXT
{
	_STRUCT_PPC_EXCEPTION_STATE     es;
	_STRUCT_PPC_THREAD_STATE        ss;
	_STRUCT_PPC_FLOAT_STATE         fs;
	_STRUCT_PPC_VECTOR_STATE        vs;
};
#endif /* __DARWIN_UNIX03 */
#endif /* _STRUCT_MCONTEXT */

#ifndef _MCONTEXT_T
#define _MCONTEXT_T
typedef _STRUCT_MCONTEXT        *mcontext_t;
#endif

#endif /* __PPC_MCONTEXT_H_ */
