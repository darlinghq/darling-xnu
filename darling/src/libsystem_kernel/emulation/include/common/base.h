#ifndef LINUX_BASE_H
#define LINUX_BASE_H

#define VISIBLE __attribute__ ((visibility ("default")))

#include <darling/emulation/common/linux_abi.h>

#ifdef __cplusplus
#define CPP_EXTERN_BEGIN extern "C" {
#define CPP_EXTERN_END }
#else
#define CPP_EXTERN_BEGIN
#define CPP_EXTERN_END
#endif

#define LINUX_SYSCALL0(nr) linux_syscall(0, 0, 0, 0, 0, 0, nr)
#define LINUX_SYSCALL1(nr, a1) linux_syscall((long)a1, 0, 0, 0, 0, 0, nr)
#define LINUX_SYSCALL2(nr, a1, a2) linux_syscall((long)a1, (long)a2, 0, 0, 0, 0, nr)
#define LINUX_SYSCALL3(nr, a1, a2, a3) linux_syscall((long)a1, (long)a2, (long)a3, 0, 0, 0, nr)
#define LINUX_SYSCALL4(nr, a1, a2, a3, a4) linux_syscall((long)a1, (long)a2, (long)a3, (long)a4, 0, 0, nr)
#define LINUX_SYSCALL5(nr, a1, a2, a3, a4, a5) linux_syscall((long)a1, (long)a2, (long)a3, (long)a4, (long)a5, 0, nr)
#define LINUX_SYSCALL6(nr, a1, a2, a3, a4, a5, a6) linux_syscall((long)a1, (long)a2, (long)a3, (long)a4, (long)a5, (long)a6, nr)

#define __SYSCALL_NARGS_X(a,b,c,d,e,f,g,h,n,...) n
#define __SYSCALL_NARGS(...) __SYSCALL_NARGS_X(__VA_ARGS__,7,6,5,4,3,2,1,0)
#define __SYSCALL_CONCAT_X(a,b) a##b
#define __SYSCALL_CONCAT(a,b) __SYSCALL_CONCAT_X(a,b)
#define LINUX_SYSCALL(...) __SYSCALL_CONCAT(LINUX_SYSCALL,__SYSCALL_NARGS(__VA_ARGS__))(__VA_ARGS__)

long linux_syscall(long a1, long a2, long a3, long a4, long a5, long a6, int nr);

// The arguments of the i386 kernel's socketcall(), which takes them as an array in memory
LINUX_ABI_BEGIN
struct linux_socketcall_args
{
	long args[6];
};
LINUX_ABI_END

#define LINUX_SOCKETCALL(call, ...) \
	LINUX_SYSCALL(__NR_socketcall, call, ((struct linux_socketcall_args) { { __VA_ARGS__ } }).args)
#define LINUX_SOCKETCALL_C(c, call, ...) \
	LINUX_SYSCALL_C(c, __NR_socketcall, call, ((struct linux_socketcall_args) { { __VA_ARGS__ } }).args)

#ifndef BUILDING_BASE_C

CPP_EXTERN_BEGIN
VISIBLE
int __linux_syscall(int nr, ...);
CPP_EXTERN_END

#endif /* BUILDING_BASE_C */

#if defined(__x86_64__) || defined(__aarch64__)
#	define LL_ARG(x) (x)
#elif defined(__ppc__)
	// the i386 Linux ABI: the low word first
#	define LL_ARG(x) (long)(unsigned long long)(x), (long)((unsigned long long)(x) >> 32)
#else
#	define LL_ARG(x) ((union { long long ll; long l[2]; }){ .ll = x }).l[0], \
			((union { long long ll; long l[2]; }){ .ll = x }).l[1]
#endif

long __darling_bsd_syscall(int nr, ...);
long __unknown_syscall(int nr, ...);

#endif // LINUX_BASE_H
