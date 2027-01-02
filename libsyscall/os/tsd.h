/*
 * Copyright (c) 2012 Apple Inc. All rights reserved.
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

#ifndef OS_TSD_H
#define OS_TSD_H

/* The low nine slots of the TSD are reserved for libsyscall usage. */
#define __TSD_RESERVED_BASE 0
#define __TSD_RESERVED_MAX 9

#define __TSD_THREAD_SELF 0
#define __TSD_ERRNO 1
#define __TSD_MIG_REPLY 2
#define __TSD_MACH_THREAD_SELF 3
#define __TSD_THREAD_QOS_CLASS 4
#define __TSD_RETURN_TO_KERNEL 5
/* slot 6 is reserved for Windows/WINE compatibility reasons */
#define __TSD_PTR_MUNGE 7
#define __TSD_MACH_SPECIAL_REPLY 8
#define __TSD_SEMAPHORE_CACHE 9

#ifndef __ASSEMBLER__

#include <stdint.h>

#ifdef __arm__
#include <arm/arch.h>
#endif

#if defined(DARLING) && !defined(__ppc__) && !defined(DARLING_HOST_XNU)
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#endif

#if defined(DARLING) && !defined(DARLING_HOST_XNU)
#ifdef __cplusplus
extern "C" {
#endif
extern int __linux_syscall(int nr, ...);
#ifdef __arm64__
__attribute__((visibility("default"))) extern long __darling_rseq_cpu_id_offset;
#endif
#ifdef __cplusplus
}
#endif
#endif

extern void _thread_set_tsd_base(void *tsd_base);

__attribute__((always_inline))
static __inline__ unsigned int
_os_cpu_number(void)
{
#if defined(__ppc__)
	/* 32-bit PowerPC user code has no way to read the CPU number, and a ppc image only ever runs
	 * emulated, where there is one logical CPU as far as it is concerned. */
	return 0;
#elif defined(DARLING_HOST_XNU) && defined(__arm64__)
	// QUIRK: XNU keeps the CPU number in TPIDR_EL0. The low 3 bits of TPIDRRO_EL0, where the Darwin arm below looks
	// for it, read as 0.
	// Not documented. Evidence: black-box reads of both registers on macOS 26.1 (tier 2).
	// Test: "(f) arm64: _os_cpu_number matches pthread_cpu_number_np" in Darling's tests/host-xnu/run.sh.
	uint64_t n;
	__asm__("mrs %0, TPIDR_EL0" : "=r" (n));
	return (unsigned int)(n & 0xfff);
#elif defined(DARLING) && !defined(DARLING_HOST_XNU)
#if defined(__x86_64__)
	// Linux stores (node << 12) | cpu in IA32_TSC_AUX, which RDTSCP returns
	// without entering the kernel; the vDSO's getcpu() reads it the same way.
	// It is used once a read agrees with getcpu() (a host kernel that does not
	// use RDTSCP leaves IA32_TSC_AUX unset even when the CPU has it).
	static int __darling_has_rdtscp = -1;
	if (__builtin_expect(__darling_has_rdtscp < 0, 0)) {
		unsigned int a, b, c, d;
		int usable = 0;
		int attempt;
		__asm__ volatile ("cpuid" : "=a" (a), "=b" (b), "=c" (c), "=d" (d) : "a" (0x80000001), "c" (0));
		(void) a; (void) b; (void) c;
		if ((d >> 27) & 1) {
			// a migration between the reads makes them disagree; try a few times
			for (attempt = 0; attempt < 3; attempt++) {
				unsigned int before = 0, after = 0, lo, hi, aux;
				__linux_syscall(__NR_getcpu, &before, 0, 0, 0, 0, 0);
				__asm__ volatile ("rdtscp" : "=a" (lo), "=d" (hi), "=c" (aux));
				__linux_syscall(__NR_getcpu, &after, 0, 0, 0, 0, 0);
				(void) lo; (void) hi;
				if (before == after) {
					usable = (aux & 0xfff) == before;
					break;
				}
			}
		}
		__darling_has_rdtscp = usable;
	}
	if (__builtin_expect(__darling_has_rdtscp, 1)) {
		unsigned int lo, hi, aux;
		__asm__ volatile ("rdtscp" : "=a" (lo), "=d" (hi), "=c" (aux));
		(void) lo; (void) hi;
		return aux & 0xfff;
	}
#elif defined(__arm64__)
	// glibc registers rseq for every thread, so the kernel keeps its cpu_id
	// current in the thread control block; it is negative until registered.
	long rseq_offset = __atomic_load_n(&__darling_rseq_cpu_id_offset, __ATOMIC_RELAXED);
	if (__builtin_expect(rseq_offset != 0, 1)) {
		int cpu = __atomic_load_n(
			(const int *)((const char *)__builtin_thread_pointer() + rseq_offset),
			__ATOMIC_RELAXED);
		if (__builtin_expect(cpu >= 0, 1))
			return (unsigned int)cpu;
	}
#endif

	unsigned int cpu_num = 0;
	/* __linux_syscall is defined with six longs, not variadic: on arm64 Darwin
	 * a variadic call passes them on the stack, where it never looks, and the
	 * kernel sees garbage (getcpu then fails with EFAULT on every call). */
	int status = ((int (*)(int, long, long, long, long, long, long))__linux_syscall)(
		__NR_getcpu, (long)&cpu_num, 0, 0, 0, 0, 0);
	// should we even check? i don't think it's possible for it to fail with these arguments
	if (status < 0) {
		return 0; // i guess?
	}

	return cpu_num;
#else // !DARLING
#if defined(__arm__)
	uintptr_t p;
	__asm__("mrc	p15, 0, %[p], c13, c0, 3" : [p] "=&r" (p));
	return (unsigned int)(p & 0x3ul);
#elif defined(__arm64__)
	uint64_t p;
	__asm__("mrs	%[p], TPIDRRO_EL0" : [p] "=&r" (p));
	return (unsigned int)p & 0x7;
#elif defined(__x86_64__) || defined(__i386__)
	struct { uintptr_t p1, p2; } p;
	__asm__("sidt %[p]" : [p] "=&m" (p));
	return (unsigned int)(p.p1 & 0xfff);
#else
#error _os_cpu_number not implemented on this architecture
#endif
#endif // !DARLING
}

/* DARLING_GUEST_GS: the library of an x86_64 guest that an emulator runs. There gs is the guest's own, as on a Mac. */
#if defined(DARLING_GUEST_GS) && !defined(__x86_64__)
#error DARLING_GUEST_GS is only supported on x86_64
#endif
#if defined(DARLING_HOST_XNU) && !defined(DARLING_GUEST_GS)

/* On a macOS host the thread register stays the host's: the guest's TSD base is in a host pthread key slot,
 * __darling_tsd_slot_offset bytes from the host thread pointer (1UL << 55 while unset, so that the read faults;
 * see wrappers/host_tsd.c). Nothing is checked: an access with an unset offset or an empty slot has to crash, not
 * share a fallback between threads. */
#ifdef __cplusplus
extern "C" {
#endif
__attribute__((visibility("default"))) extern unsigned long __darling_tsd_slot_offset;
#ifdef __cplusplus
}
#endif

__attribute__((always_inline))
static __inline__ void**
_os_tsd_get_base(void)
{
	unsigned long offset = __darling_tsd_slot_offset;
#if defined(__arm64__)
	uintptr_t host;
	__asm__("mrs %0, TPIDRRO_EL0" : "=r" (host));
	/* the low 3 bits are cleared, as the Darwin arm below does */
	return *(void***)((host & ~(uintptr_t)0x7) + offset);
#elif defined(__x86_64__)
	void** base;
	/* volatile: the slot changes under the compiler when a thread sets its base */
	__asm__ __volatile__("movq %%gs:(%1), %0" : "=r" (base) : "r" (offset));
	return base;
#else
#error the macOS host build has arm64 and x86_64 only
#endif
}
#define _os_tsd_get_base()  _os_tsd_get_base()

#elif defined(__i386__) || defined(__x86_64__)

#if defined(__has_attribute)
#if __has_attribute(address_space)
#define OS_GS_RELATIVE  __attribute__((address_space(256)))
#endif
#endif

#ifdef OS_GS_RELATIVE
#define _os_tsd_get_base() ((void * OS_GS_RELATIVE *)0)
#else
__attribute__((always_inline))
static __inline__ void*
_os_tsd_get_direct(unsigned long slot)
{
	void *ret;
	__asm__("mov %%gs:%1, %0" : "=r" (ret) : "m" (*(void **)(slot * sizeof(void *))));
	return ret;
}

__attribute__((always_inline))
static __inline__ int
_os_tsd_set_direct(unsigned long slot, void *val)
{
#if defined(__i386__) && defined(__PIC__)
	__asm__("movl %1, %%gs:%0" : "=m" (*(void **)(slot * sizeof(void *))) : "rn" (val));
#elif defined(__i386__) && !defined(__PIC__)
	__asm__("movl %1, %%gs:%0" : "=m" (*(void **)(slot * sizeof(void *))) : "ri" (val));
#else
	__asm__("movq %1, %%gs:%0" : "=m" (*(void **)(slot * sizeof(void *))) : "rn" (val));
#endif
	return 0;
}
#endif

#elif defined(__arm__) || defined(__arm64__)

#if defined(DARLING) && defined(__arm64__)
/* On Linux/aarch64, TPIDRRO_EL0 is owned by Linux pthread, not Darwin TSD.
 * Phase 3 stores the Darwin TSD base in a tid-keyed hash table accessed via
 * sys_thread_get_tsd_base(). Use that instead of the hardware register.
 *
 * When the loader has announced a TLS slot (__darling_tsd_slot_offset, the
 * slot's offset from the thread pointer, ~0UL if it did not), the thread's base
 * is in it once the thread has set one, so read it here without a call, and
 * every time: a thread sets its base while it runs. */
#ifdef __cplusplus
extern "C" {
#endif
__attribute__((visibility("default"))) extern void* sys_thread_get_tsd_base(void);
__attribute__((visibility("default"))) extern unsigned long __darling_tsd_slot_offset;
#ifdef __cplusplus
}
#endif

__attribute__((always_inline))
static __inline__ void**
_os_tsd_get_base(void)
{
	unsigned long offset = __atomic_load_n(&__darling_tsd_slot_offset, __ATOMIC_RELAXED);
	if (__builtin_expect(offset != ~0UL, 1)) {
		void* base = __atomic_load_n((void* const*)((uintptr_t)__builtin_thread_pointer() + offset), __ATOMIC_RELAXED);
		if (__builtin_expect(base != 0, 1))
			return (void**)base;
	}
	return (void**)sys_thread_get_tsd_base();
}
#define _os_tsd_get_base()  _os_tsd_get_base()
#else
__attribute__((always_inline, pure))
static __inline__ void**
_os_tsd_get_base(void)
{
#if defined(__arm__)
	uintptr_t tsd;
	__asm__("mrc p15, 0, %0, c13, c0, 3\n"
                "bic %0, %0, #0x3\n" : "=r" (tsd));
	/* lower 2-bits contain CPU number */
#elif defined(__arm64__)
	uint64_t tsd;
	__asm__("mrs %0, TPIDRRO_EL0\n"
                "bic %0, %0, #0x7\n" : "=r" (tsd));
	/* lower 3-bits contain CPU number */
#endif

	return (void**)(uintptr_t)tsd;
}
#define _os_tsd_get_base()  _os_tsd_get_base()
#endif /* DARLING && __arm64__ */

#elif defined(__ppc__)

/* The thread-specific data base of a thread is kept in SPRG3, which user mode can read. */
__attribute__((always_inline, pure))
static __inline__ void**
_os_tsd_get_base(void)
{
	uintptr_t tsd;
	__asm__("mfspr %0, 259" : "=r" (tsd));
	return (void**)tsd;
}
#define _os_tsd_get_base()  _os_tsd_get_base()

#else
#error _os_tsd_get_base not implemented on this architecture
#endif

#ifdef _os_tsd_get_base
__attribute__((always_inline))
static __inline__ void*
_os_tsd_get_direct(unsigned long slot)
{
	return _os_tsd_get_base()[slot];
}

__attribute__((always_inline))
static __inline__ int
_os_tsd_set_direct(unsigned long slot, void *val)
{
	_os_tsd_get_base()[slot] = val;
	return 0;
}
#endif

__attribute__((always_inline, pure))
static __inline__ uintptr_t
_os_ptr_munge_token(void)
{
	return (uintptr_t)_os_tsd_get_direct(__TSD_PTR_MUNGE);
}

__attribute__((always_inline, pure))
static __inline__ uintptr_t
_os_ptr_munge(uintptr_t ptr)
{
	return ptr ^ _os_ptr_munge_token();
}
#define _OS_PTR_MUNGE(_ptr) _os_ptr_munge((uintptr_t)(_ptr))
#define _OS_PTR_UNMUNGE(_ptr) _os_ptr_munge((uintptr_t)(_ptr))

#else // __ASSEMBLER__

#define _OS_TSD_OFFSET(_key) \
	((__POINTER_WIDTH__/__CHAR_BIT__)*_key)

#if defined(__i386__) || defined(__x86_64__)

#define _OS_PTR_MUNGE(_reg) \
	xor %gs:_OS_TSD_OFFSET(__TSD_PTR_MUNGE), _reg

#define _OS_PTR_UNMUNGE(_reg) \
	_OS_PTR_MUNGE(_reg)

#elif defined(__arm__) || defined(__arm64__)

#if defined(__arm__)

#define _OS_PTR_MUNGE_TOKEN(_reg, _token) \
	mrc p15, 0, _reg, c13, c0, 3; \
	bic	_reg, _reg, #3; \
	ldr	_token, [ _reg,  #_OS_TSD_OFFSET(__TSD_PTR_MUNGE) ]

#elif defined(__arm64__)

#if defined(DARLING)
/* On Linux/aarch64, TPIDRRO_EL0 is owned by the kernel (returns 0 to user
 * mode), and TPIDR_EL0 belongs to glibc's pthread, not Darwin TSD. The C-side
 * Darwin TSD lookup uses a tid-keyed hash table (see tls.c) which we cannot
 * cheaply call from asm. Disable PTR_MUNGE here by using a zero token —
 * XOR-with-zero is the identity transform, so setjmp/longjmp still match,
 * we just lose the obfuscation hardening. The same change is required for
 * any other asm site using _OS_PTR_MUNGE on darling arm64. */
#define _OS_PTR_MUNGE_TOKEN(_reg, _token) \
	mov	_token, #0
#else
#define _OS_PTR_MUNGE_TOKEN(_reg, _token) \
	mrs _reg, TPIDRRO_EL0 %% \
	and	_reg, _reg, #~0x7 %% \
	ldr	_token, [ _reg,  #_OS_TSD_OFFSET(__TSD_PTR_MUNGE) ]
#endif // DARLING

#endif // defined(__arm64__)

#define _OS_PTR_MUNGE(_regdest, _regsrc, _token) \
	eor _regdest, _regsrc, _token

#define _OS_PTR_UNMUNGE(_regdest, _regsrc, _token) \
	_OS_PTR_MUNGE(_regdest, _regsrc, _token)

#endif // defined(__arm__) || defined(__arm64__)

#endif // __ASSEMBLER__

#endif // OS_TSD_H
