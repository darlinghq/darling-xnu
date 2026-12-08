// Copyright (C) 2026 Lubos Dolezel
#ifndef DARLING_EMULATION_LINUX_ABI_H
#define DARLING_EMULATION_LINUX_ABI_H

// The Linux interface this layer speaks below it.
//
// The 32-bit PowerPC slice runs emulated (mldr's ppc backend), and talks to mldr with the i386 Linux ABI: the i386
// system call numbers, constants and structure layouts, in little-endian byte order. Everything that crosses to the
// host in memory has to be stored that way:
//
// - Structures of the Linux interface are defined between LINUX_ABI_BEGIN and LINUX_ABI_END. In the ppc build their
//   scalar fields are stored little-endian (GCC's scalar_storage_order) and aligned as i386 aligns them (at most 4
//   bytes), so the code that fills them in and reads them is the same as on i386. Elsewhere the two macros do
//   nothing.
// - Pointer fields of such structures are declared with LINUX_PTR(type): the storage order does not apply to
//   pointers, so in the ppc build they are integers, which the compiler stores in the structure's order.
// - Scalars that the kernel reads or writes through a pointer argument outside of such a structure (an int array, a
//   futex word, a signal mask) are converted with linux_le16(), linux_le32() and linux_le64() before the call and
//   after it. Each converts in both directions, and is the identity where the host byte order is the native one.

#if defined(__ppc__)

#define LINUX_ABI_GUEST_BIG_ENDIAN 1

#define LINUX_ABI_BEGIN \
	_Pragma("pack(push, 4)") \
	_Pragma("scalar_storage_order little-endian")
#define LINUX_ABI_END \
	_Pragma("scalar_storage_order default") \
	_Pragma("pack(pop)")

#define LINUX_PTR(type) unsigned long

#define linux_le16(x) ((unsigned short)__builtin_bswap16((unsigned short)(x)))
#define linux_le32(x) ((unsigned int)__builtin_bswap32((unsigned int)(x)))
#define linux_le64(x) ((unsigned long long)__builtin_bswap64((unsigned long long)(x)))

#else

#define LINUX_ABI_BEGIN
#define LINUX_ABI_END

#define LINUX_PTR(type) type

#define linux_le16(x) ((unsigned short)(x))
#define linux_le32(x) ((unsigned int)(x))
#define linux_le64(x) ((unsigned long long)(x))

#endif

#ifdef LINUX_ABI_GUEST_BIG_ENDIAN

// A few system calls compare a register argument with a word in memory (futex), or take plain C types whose layout
// is the i386 one but whose callers fill them in natively (struct timespec, int[2], linux_sigset_t, the socklen_t of
// the socket calls and the integer values of socket options, struct pollfd, and the int or struct winsize that the
// descriptor and terminal ioctls take):
// linux_abi_call() converts what these calls read before it makes the call with fn, and what they wrote after it.
// linux_syscall() is linux_abi_call() with linux_syscall_direct(), which makes the call as it is.
typedef long (*linux_abi_syscall_fn)(long a1, long a2, long a3, long a4, long a5, long a6, int nr);

long linux_abi_call(linux_abi_syscall_fn fn, long a1, long a2, long a3, long a4, long a5, long a6, int nr);
long linux_syscall_direct(long a1, long a2, long a3, long a4, long a5, long a6, int nr);

#else

#define linux_syscall_direct linux_syscall

#endif

// Converts the n 32-bit words at p in place (the identity where no conversion is needed)
static inline void linux_le32_array(void* p, unsigned long n)
{
#ifdef LINUX_ABI_GUEST_BIG_ENDIAN
	unsigned int* w = (unsigned int*)p;
	for (unsigned long i = 0; i < n; i++)
		w[i] = linux_le32(w[i]);
#else
	(void)p;
	(void)n;
#endif
}

// The same for 64-bit words
static inline void linux_le64_array(void* p, unsigned long n)
{
#ifdef LINUX_ABI_GUEST_BIG_ENDIAN
	unsigned long long* w = (unsigned long long*)p;
	for (unsigned long i = 0; i < n; i++)
		w[i] = linux_le64(w[i]);
#else
	(void)p;
	(void)n;
#endif
}

#endif // DARLING_EMULATION_LINUX_ABI_H
