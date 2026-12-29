#include <darling/emulation/xnu_syscall/machdep/impl/tls.h>
#include <stdint.h>

#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

#define ARCH_SET_GS	0x1001

#if defined(__aarch64__)
// On ARM64 Linux, there's only one user TLS register (TPIDR_EL0), already
// used by Linux pthreads. We cannot use a __thread variable here because:
//   1. tls.c.o gets linked into dyld (the loader executable, via libsystem_kernel_static64.a)
//   2. The dyld executable bootstraps before TLV support, so __thread variables
//      compiled for Darwin emit unresolved __tlv_bootstrap references at link time.
// Instead, we use a small open-addressed hash table keyed by Linux tid (from gettid).
// This is slower than a register but works correctly without TLV.

#define TSD_TABLE_BITS 10
#define TSD_TABLE_SIZE (1u << TSD_TABLE_BITS)  /* 1024; > expected max thread count */

struct tsd_entry {
	long tid;       /* Linux tid; 0 means empty slot */
	void* base;
};

static struct tsd_entry tsd_table[TSD_TABLE_SIZE];

/* Optional native-loader-owned ELF TLS slot. Older loaders omit the apple
 * metadata, retaining table lookup and the cached-instruction trap fallback.
 * Exported so that os/tsd.h can read the slot where it is used. */
__attribute__((visibility("default")))
unsigned long __darling_tsd_slot_offset = ~0UL;
unsigned long sys_thread_get_native_tsd_slot_offset(void) {
    return __atomic_load_n(&__darling_tsd_slot_offset, __ATOMIC_RELAXED);
}
static void publish_native_tsd_slot(void* base) {
    unsigned long offset = __atomic_load_n(&__darling_tsd_slot_offset, __ATOMIC_RELAXED);
    if (offset != ~0UL)
        __atomic_store_n((void**)((uintptr_t)__builtin_thread_pointer() + offset), base, __ATOMIC_RELEASE);
}
void sys_thread_set_native_tsd_slot_offset(unsigned long offset) {
    // The cache's LDR unsigned immediate is an aligned 12-bit count of words.
    if (offset < 16 || offset > 32760 || (offset & 7))
        return;
    __atomic_store_n(&__darling_tsd_slot_offset, offset, __ATOMIC_RELAXED);
    publish_native_tsd_slot(sys_thread_get_tsd_base());
}


/* Fallback zero TSD page returned before pthread/dyld has set up a real one.
 * Some early-init code in dyld (e.g. __os_once) dereferences offsets off the
 * TSD base before _pthread_set_self_dyld() has called us. Returning NULL there
 * causes a NULL-deref SIGSEGV; returning a zero page makes those reads return 0
 * and lets initialization proceed until pthread installs the real TSD. The
 * page is intentionally 4K-aligned and big enough for the largest TSD index. */
static void* __attribute__((aligned(4096))) tsd_zero_page[4096 / sizeof(void*)];

static inline unsigned int tsd_hash(long tid)
{
	/* Multiplicative (Fibonacci) hash using the top bits of the product; collisions
	 * are resolved by linear probing. The low bits of the product would only depend on
	 * the low bits of the thread pointer, and those are the same for every thread with
	 * the same stack size (glibc puts it at a fixed offset in a page-aligned mapping),
	 * which piled all such threads into one bucket. */
	return (unsigned int)(((unsigned long)tid * 0x9E3779B97F4A7C15ul) >> (64 - TSD_TABLE_BITS));
}

/* Use the Linux thread pointer (TPIDR_EL0) as the thread identity. It's a
 * unique address per pthread, readable without a syscall, and stable across
 * the thread's lifetime. Using gettid() here would call __NR_gettid on every
 * TSD access (~ tens of thousands per second), wasting CPU. */
static inline long current_tid(void)
{
	return (long)__builtin_thread_pointer();
}

/* The table lookup: the base this copy of the library was given for the calling thread, or the zero page. */
static void* tsd_table_lookup(void)
{
	long tid = current_tid();
	unsigned int i = tsd_hash(tid);
	for (unsigned int step = 0; step < TSD_TABLE_SIZE; step++)
	{
		struct tsd_entry* e = &tsd_table[(i + step) & (TSD_TABLE_SIZE - 1)];
		long entry_tid = e->tid;
		if (entry_tid == tid) {
			/* base is still NULL if this thread is inside tsd_set() between claiming
			 * the slot and storing it (e.g. a signal handler running in between). */
			void* base = e->base;
			return base ? base : tsd_zero_page;
		}
		if (entry_tid == 0)
			break;
	}
	return tsd_zero_page;
}

/* There is deliberately no global "last lookup" cache: a tid/base pair kept in
 * two shared variables can be torn by another thread between the two reads,
 * handing this thread another thread's TSD (errno, pthread_self, pthread keys,
 * thread-local variables).
 *
 * Once the loader has given us its TLS slot, the base is one load from the
 * thread pointer: it is the value tsd_set() published for this thread, and the
 * one the shared cache's rewritten TPIDRRO_EL0 reads see. The slot is zero in a
 * new thread, whose TLS block glibc clears, until the thread sets its base, and
 * then the table (which reaches the zero page) is the answer as it always was.
 * Without the slot, the table's lookup (usually one probe) is what is left.
 *
 * Each table entry is only ever read and written by its own thread; the only
 * shared step is claiming an empty slot, which uses compare-and-swap. */
__attribute__((visibility("default")))
void* sys_thread_get_tsd_base(void)
{
	unsigned long offset = __atomic_load_n(&__darling_tsd_slot_offset, __ATOMIC_RELAXED);
	if (offset != ~0UL) {
		void* base = __atomic_load_n((void* const*)((uintptr_t)__builtin_thread_pointer() + offset), __ATOMIC_RELAXED);
		if (base)
			return base;
	}
	return tsd_table_lookup();
}

static void tsd_set(long tid, void* base)
{
	unsigned int i = tsd_hash(tid);
	for (unsigned int step = 0; step < TSD_TABLE_SIZE; step++)
	{
		struct tsd_entry* e = &tsd_table[(i + step) & (TSD_TABLE_SIZE - 1)];
		if (e->tid == tid || __sync_bool_compare_and_swap(&e->tid, 0, tid))
		{
			e->base = base;
			return;
		}
	}
	/* Table full; this would only happen with > 1024 concurrent threads.
	 * Real Darwin TSD never spills, so behavior is undefined here. */
}

/* Whether the calling thread has a TSD base registered in this copy of the table
 * (dyld links a separate static copy). Only lkm.c uses it, so it stays out of
 * libsystem_kernel's exports. */
bool sys_thread_has_tsd_base(void)
{
	long tid = current_tid();
	unsigned int i = tsd_hash(tid);
	for (unsigned int step = 0; step < TSD_TABLE_SIZE; step++)
	{
		long entry_tid = tsd_table[(i + step) & (TSD_TABLE_SIZE - 1)].tid;
		if (entry_tid == tid)
			return true;
		if (entry_tid == 0)
			break;
	}
	return false;
}

/* TPIDR_EL0-relative offset of glibc's rseq cpu_id field, whose value the
 * kernel keeps current across migrations. 0 means glibc did not register rseq,
 * and _os_cpu_number() then keeps using getcpu. Exported so os/tsd.h can read
 * it inline without a cross-dylib call on every CPU number lookup. */
__attribute__((visibility("default")))
long __darling_rseq_cpu_id_offset = 0;

/* mldr passes the offset of cpu_id_start; cpu_id follows it. The value is set
 * once, from mach_driver_init() before the process runs other threads, so the
 * accesses are relaxed: an acquire load would compile to ldapr, an instruction
 * hosts older than Armv8.3 lack, on every CPU number read. */
void sys_thread_set_rseq_cpu_id_offset(unsigned long cpu_id_start_offset)
{
	__atomic_store_n(&__darling_rseq_cpu_id_offset, (long)(cpu_id_start_offset + 4UL), __ATOMIC_RELAXED);
}

/* Kept exported for ABI compatibility with existing callers. */
__attribute__((visibility("default")))
long sys_thread_get_rseq_cpu_id_offset(void)
{
	return __atomic_load_n(&__darling_rseq_cpu_id_offset, __ATOMIC_RELAXED);
}
#endif

void sys_thread_set_tsd_base(void* ptr, int unk)
{
#ifdef __x86_64__
	LINUX_SYSCALL(__NR_arch_prctl, ARCH_SET_GS, ptr);
#elif defined(__i386__)
	struct user_desc
	{
		unsigned int  entry_number;
		unsigned long base_addr;
		unsigned int  limit;
		unsigned int  seg_32bit:1;
		unsigned int  contents:2;
		unsigned int  read_exec_only:1;
		unsigned int  limit_in_pages:1;
		unsigned int  seg_not_present:1;
		unsigned int  useable:1;
	};

	struct user_desc desc;
	static int entry_number = -1;

	desc.base_addr = (unsigned long) ptr;
	desc.limit = 4096;
	desc.seg_32bit = 1;
	desc.contents = 0;
	desc.read_exec_only = 0;
	desc.limit_in_pages = 1;
	desc.seg_not_present = 0;
	desc.useable = 1;
	desc.entry_number = entry_number;

	LINUX_SYSCALL(__NR_set_thread_area, &desc);

	entry_number = desc.entry_number;
	// %gs, as on macOS: i386 Darwin code reads its TSD through it
	__asm__ ("movl %0, %%gs" :: "r" (desc.entry_number*8 + 3));
#elif defined(__aarch64__)
	tsd_set(current_tid(), ptr);
	publish_native_tsd_slot(ptr);
#elif defined(__ppc__)
	// The base is kept in SPRG3, which user code reads as SPR 259 (os/tsd.h). User mode cannot write it: mldr's ppc
	// backend sets it from r3 on "sc 2", one of its Darling-private system calls.
	register void* base asm("r3") = ptr;
	__asm__ volatile (".long 0x44000042" :: "r" (base) : "memory");
#endif
}
