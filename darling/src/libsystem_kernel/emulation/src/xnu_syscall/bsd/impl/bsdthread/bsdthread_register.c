#include <darling/emulation/xnu_syscall/bsd/impl/bsdthread/bsdthread_register.h>

#include <sys/errno.h>
#include <stddef.h>
#include <stdint.h>
#include <pthread/tsd_private.h>
#include <mach/thread_policy_private.h>

// the encoding of pthread_priority_t, which is shared between libpthread and the kernel
#define PRIVATE 1
#define __PTHREAD_EXPOSE_INTERNALS__ 1
#include <pthread/priority_private.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/common/tsd.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/linux_premigration/signal/sigexc.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/common/simple.h>

#include <darlingserver/rpc.h>

int pthread_obj_size;
bsdthread_entry_t pthread_entry_point;
bsdwqthread_entry_t wqueue_entry_point;

// libpthread's published registration feature bits (kern/kern_internal.h).
#define PTHREAD_FEATURE_QOS_MAINTENANCE 0x10
#define PTHREAD_FEATURE_KEVENT 0x40
#define PTHREAD_FEATURE_WORKLOOP 0x80

struct _pthread_registration_data {
	uint64_t version;

	uint64_t dispatch_queue_offset;
	uint64_t main_qos;
	uint32_t tsd_offset;
	uint32_t return_to_kernel_offset;
	uint32_t mach_thread_self_offset;
} __attribute__ ((packed));

static struct _pthread_registration_data g_pth_regdata;
static bool g_registered = false;

bool bsdthread_registered(void)
{
	return g_registered;
}

static uintptr_t* cancel_marked_slot(uintptr_t pthread_handle)
{
	uintptr_t tsd = pthread_handle + g_pth_regdata.tsd_offset;
	return (uintptr_t*) tsd + __PTK_DARLING_CANCEL_MARKED;
}

uintptr_t* bsdthread_cancel_marked_slot(void)
{
	return cancel_marked_slot(_pthread_getspecific_direct(_PTHREAD_TSD_SLOT_PTHREAD_SELF));
}

void set_thread_handles(uintptr_t pthread_handle)
{
	uintptr_t tsd = pthread_handle + g_pth_regdata.tsd_offset;
	uintptr_t dispatch_qaddr = tsd + g_pth_regdata.dispatch_queue_offset;
	uintptr_t* cancel_marked = cancel_marked_slot(pthread_handle);

	*cancel_marked = 0;
	if (dserver_rpc_set_thread_handles(pthread_handle, dispatch_qaddr, (uintptr_t) cancel_marked) < 0) {
		__simple_abort();
	}
}

long sys_bsdthread_register(void* thread_start, void* wqthread, int pthsize,
		struct _pthread_registration_data* pth_regdata,
		unsigned long pth_regdata_len, unsigned long long dpq_offset)
{
	pthread_obj_size = pthsize;
	pthread_entry_point = (bsdthread_entry_t) thread_start;
	wqueue_entry_point = (bsdwqthread_entry_t) wqthread;

	// Answer with the QoS the main thread starts with: libpthread reports it as qos_class_main() and gives it to
	// the main thread. On macOS, qos_class_main() of a process is QOS_CLASS_DEFAULT (the legacy class), never
	// QOS_CLASS_UNSPECIFIED, and code that builds on it rejects an unspecified class.
	if (pth_regdata_len >= offsetof(struct _pthread_registration_data, main_qos) + sizeof(pth_regdata->main_qos))
		pth_regdata->main_qos = _pthread_priority_make_from_thread_qos(THREAD_QOS_LEGACY, 0, 0);

	g_pth_regdata = *pth_regdata;

	set_thread_handles(_pthread_getspecific_direct(_PTHREAD_TSD_SLOT_PTHREAD_SELF));

	// libpthread has set up the TSD of this thread, and it does so for every thread it creates later
	g_registered = true;

	// The PowerPC slice has no workqueue threads (wqueue_entry_point_asm_jump).
#if defined(VARIANT_DYLD) || defined(__ppc__)
	return 0;
#else
	return PTHREAD_FEATURE_QOS_MAINTENANCE | PTHREAD_FEATURE_KEVENT | PTHREAD_FEATURE_WORKLOOP;
#endif
}

// Before you make any changes to the assembly code, I strongly recommend looking at the `_thread_start`
// code. `_thread_start` does not follow the usual calling conventions you would expect. You can find the
// source in `libpthread/src/pthread_asm.S`.
void pthread_entry_point_wrapper(void* self, int thread_port, void* funptr,
		void* funarg, unsigned long stack_addr, unsigned int flags)
{
	sigexc_thread_setup();

	set_thread_handles((uintptr_t) self);

	// No additional function calls should occur beyond this point. Otherwise, we will risk our
	// registers being call-clobbered. I recommend reading the following doc for more details:
	// https://gcc.gnu.org/onlinedocs/gcc/Local-Register-Variables.html
#if __x86_64__
	register void*         arg1 asm("rdi") = self;
	register int           arg2 asm("esi") = thread_port;
	register void*         arg3 asm("rdx") = funptr;
	register void*         arg4 asm("rcx") = funarg;
	register unsigned long arg5 asm("r8")  = stack_addr;
	register unsigned int  arg6 asm("r9d") = flags;
#elif __i386__
	register void*         arg1 asm("eax") = self;
	register int           arg2 asm("ebx") = thread_port;
	register void*         arg3 asm("ecx") = funptr;
	register void*         arg4 asm("edx") = funarg;
	register unsigned long arg5 asm("edi") = stack_addr;
	register unsigned int  arg6 asm("esi") = flags;
#elif defined(__aarch64__) || defined(__arm64__)
	register void*         arg1 asm("x0") = self;
	register int           arg2 asm("w1") = thread_port;
	register void*         arg3 asm("x2") = funptr;
	register void*         arg4 asm("x3") = funarg;
	register unsigned long arg5 asm("x4") = stack_addr;
	register unsigned int  arg6 asm("w5") = flags;
#elif defined(__ppc__)
	register void*         arg1 asm("r3") = self;
	register int           arg2 asm("r4") = thread_port;
	register void*         arg3 asm("r5") = funptr;
	register void*         arg4 asm("r6") = funarg;
	register unsigned long arg5 asm("r7") = stack_addr;
	register unsigned int  arg6 asm("r8") = flags;
#endif

#if __x86_64__
	__asm__ __volatile__ (
		// `_thread_start` does not expect the stack to be aligned (using the
		// call instruction will add the return address to the stack, causing
		// it to be aligned).
		"jmpq *%[pthread_entry_point]\n"
		::
		// Arguments follow the usual x86_64 calling conventions.
		"r"(arg1),"r"(arg2),"r"(arg3),"r"(arg4),"r"(arg5),"r"(arg6),
		[pthread_entry_point] "r"(pthread_entry_point)
	);
#elif __i386__
	__asm__ __volatile__ (
		// `_thread_start` does not expect the stack to be aligned.
		"jmpl *%[pthread_entry_point]\n"
		::
		// `_thread_start` does not follow the i386 calling conventions
		// for arguments. Instead of storing the arguments into the stack,
		// the arguments are stored in the registers.
		"r"(arg1),"r"(arg2),"r"(arg3),"r"(arg4),"r"(arg5),"r"(arg6),
		[pthread_entry_point] "rmi"(pthread_entry_point)
	);
#elif defined(__aarch64__) || defined(__arm64__)
	__asm__ __volatile__ (
		"br %[pthread_entry_point]\n"
		::
		"r"(arg1),"r"(arg2),"r"(arg3),"r"(arg4),"r"(arg5),"r"(arg6),
		[pthread_entry_point] "r"(pthread_entry_point)
	);
#elif defined(__ppc__)
	__asm__ __volatile__ (
		// `_thread_start` takes its arguments in r3-r8, as a C function does.
		"mtctr %[pthread_entry_point]\n"
		"bctr\n"
		::
		"r"(arg1),"r"(arg2),"r"(arg3),"r"(arg4),"r"(arg5),"r"(arg6),
		[pthread_entry_point] "r"(pthread_entry_point)
		: "ctr"
	);
#else
	#error "Missing assembly for architecture"
	// pthread_entry_point(self, thread_port, funptr, funarg, stack_addr, flags);
#endif

	// `_thread_start` actually does actually return, but since we are jumping to 
	// (instead of calling) `_thread_start`, `_thread_start` will return to the 
	// method that called this method.
	__builtin_unreachable();
}

// Called once when a workqueue thread starts; reused threads call wqueue_entry_point_asm_jump directly.
void wqueue_entry_point_wrapper(void* self, int thread_port, void* stackaddr,
		void* item, int reuse, int nevents)
{
	sigexc_thread_setup();
	set_thread_handles((uintptr_t) self);
	wqueue_entry_point_asm_jump(self, thread_port, stackaddr, item, reuse, nevents);
}

// Before you make any changes to the assembly code, I strongly recommend looking at the `_start_wqthread`
// code. `_start_wqthread` does not follow the usual calling conventions you would expect. You can find the
// source in `libpthread/src/pthread_asm.S`.
void wqueue_entry_point_asm_jump(void* self, int thread_port, void* stackaddr,
		void* item, int reuse, int nevents) {
	
	// No additional function calls should occur beyond this point. Otherwise, we will risk our
	// registers being call-clobbered. I recommend reading the following doc for more details:
	// https://gcc.gnu.org/onlinedocs/gcc/Local-Register-Variables.html
#if __x86_64__
	register void* arg1 asm("rdi") = self;
	register int   arg2 asm("esi") = thread_port;
	register void* arg3 asm("rdx") = stackaddr;
	register void* arg4 asm("rcx") = item;
	register int   arg5 asm("r8d") = reuse;
	register int   arg6 asm("r9d") = nevents;
#elif __i386__
	register void* arg1 asm("eax") = self;
	register int   arg2 asm("ebx") = thread_port;
	register void* arg3 asm("ecx") = stackaddr;
	register void* arg4 asm("edx") = item;
	register int   arg5 asm("edi") = reuse;
	register int   arg6 asm("esi") = nevents;
#elif defined(__aarch64__) || defined(__arm64__)
	register void* arg1 asm("x0") = self;
	register int   arg2 asm("w1") = thread_port;
	register void* arg3 asm("x2") = stackaddr;
	register void* arg4 asm("x3") = item;
	register int   arg5 asm("w4") = reuse;
	register int   arg6 asm("w5") = nevents;
#endif

#if __x86_64__
	__asm__ __volatile__ (
		// `_start_wqthread` does not expect the stack to be aligned (using the
		// call instruction will add the return address to the stack, causing
		// it to be aligned).
		// The kernel enters a workqueue thread on an empty stack, including when reusing one.
		// self sits right above the usable stack. Without this, every reuse of a thread
		// keeps the frames of the syscall that parked it, until the stack overflows.
		"movq %%rdi, %%rsp\n"
		"xorq %%rbp, %%rbp\n"
		"jmpq *%[wqueue_entry_point]\n"
		::
		// Arguments follow the usual x86_64 calling conventions.
		"r"(arg1),"r"(arg2),"r"(arg3),"r"(arg4),"r"(arg5),"r"(arg6),
		[wqueue_entry_point] "r"(wqueue_entry_point)
	);
#elif __i386__
	__asm__ __volatile__ (
		// As on x86_64, the kernel enters a workqueue thread on an empty stack whose top
		// is self, which is 16-byte aligned. `_start_wqthread` relies on that alignment
		// to keep every frame below it aligned. The frame of this function is not
		// aligned when it is called from `workq_kernreturn` on a reused thread, and SSE
		// spills to the stack then fault with SIGSEGV. Staying on this stack would also
		// leak the frames of the syscall that parked the thread.
		// All general purpose registers but ebp carry arguments, and the entry point may
		// be addressed relative to esp or ebp, so it is copied to the top of the new
		// stack while the old one is still current, and entered with ret.
		"pushl %[wqueue_entry_point]\n"
		"popl -4(%[self])\n"
		"leal -4(%[self]), %%esp\n"
		"xorl %%ebp, %%ebp\n"
		"ret\n"
		::
		// `_start_wqthread` does not follow the i386 calling conventions
		// for arguments. Instead of storing the arguments into the stack,
		// the arguments are stored in the registers.
		[self] "r"(arg1),"r"(arg2),"r"(arg3),"r"(arg4),"r"(arg5),"r"(arg6),
		[wqueue_entry_point] "rmi"(wqueue_entry_point)
	);
#elif defined(__aarch64__) || defined(__arm64__)
	__asm__ __volatile__ (
		// Workqueue threads are allocated with `self` immediately above
		// the stack. Re-entry must discard the previous workqueue frames;
		// stackaddr (x2) is the bottom, not the top, of that stack.
		// Save the target before clearing FP/LR in case the compiler used
		// either register for the input operand.
		"mov x16, %[wqueue_entry_point]\n"
		"mov x29, xzr\n"
		"mov x30, xzr\n"
		"mov sp, %[stack_top]\n"
		"br x16\n"
		::
		"r"(arg1),"r"(arg2),"r"(arg3),"r"(arg4),"r"(arg5),"r"(arg6),
		[stack_top] "r"(arg1),
		[wqueue_entry_point] "r"(wqueue_entry_point)
		: "memory", "x16"
	);
#elif defined(__ppc__)
	// The ppc slice has no workqueue threads (no libdispatch; libpthread's _start_wqthread is not built for it).
	(void)self; (void)thread_port; (void)stackaddr; (void)item; (void)reuse; (void)nevents;
	__builtin_trap();
#else
	#error "Missing assembly for architecture"
	// wqueue_entry_point(self, thread_port, stackaddr, item, reuse, nevents);
#endif

	// _start_wqthread never returns
	__builtin_unreachable();
}
