#include <darling/emulation/xnu_syscall/bsd/impl/mman/mman.h>
#include <darling/emulation/common/dc_mseal.h>

#include <stdint.h>
#include <unistd.h>
#include <string.h>
#include <mach/vm_page_size.h>
#include <mach/vm_param.h>
#include <darling/emulation/conversion/mman/duct_mman.h>
#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/fcntl/fcntl.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darlingserver/rpc.h>

/* maximum protection, as XNU keeps it per map entry.
 *
 * Linux has no maximum protection, so before this every mprotect() and
 * mach_vm_protect() was allowed whatever an earlier mach_vm_protect(set_maximum)
 * or the main executable's segment maxprot said. Observed on macOS 26.7.3
 * and 10.14.4: after lowering the maximum to read-only, asking for write fails
 * (EACCES / KERN_PROTECTION_FAILURE) and so does raising the maximum again;
 * the main executable's __TEXT (maxprot r-x) cannot be made writable; a
 * dylib's __TEXT can; VM_PROT_COPY gives a private copy that accepts the new
 * protection.
 * Test: darling/tests/vm-maximum-protection.c
 *
 * Only capped ranges are recorded: a range with no entry has the full
 * maximum. One table per process, shared by dyld's static copy of this file
 * and by libsystem_kernel.dylib's: dyld owns the storage and the dylib looks
 * it up through dyld_func_lookup("__dyld_get_maxprot_table"). With an older
 * dyld that has no such entry the dylib finds no table and enforces nothing.
 * A fork child inherits it with the rest of the address space.
 *
 * Off by default: macOS's own restrictions are not enforced unless the
 * environment variable DARLING_ENFORCE_MAX_PROTECTION is set to something
 * other than empty or 0. dyld reads it once at startup and marks the shared
 * table enabled (libsystem_kernel runs before any defaults are available and
 * does not read the environment itself). With it unset nothing is recorded,
 * mprotect()/mach_vm_protect() never fail because of a maximum, and
 * mach_vm_protect(set_maximum) behaves as it did before. */
#define DC_MAXPROT_ALL 7 /* VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE */
#define DC_MAXPROT_CAP 4096
struct dc_maxprot_entry {
	unsigned long start, end; /* page aligned, [start, end) */
	int max;
};
struct dc_maxprot_table {
	int lock;
	int count; /* entries sorted by start, not overlapping */
	int overflow; /* set when an entry could not be recorded (fails open) */
	int enabled; /* DARLING_ENFORCE_MAX_PROTECTION was set when dyld started: nothing is recorded or checked otherwise */
	struct dc_maxprot_entry e[DC_MAXPROT_CAP];
};

#ifdef VARIANT_DYLD
static struct dc_maxprot_table dc_maxprot_storage;
void* __darling_maxprot_table_pointer(void)
{
	return &dc_maxprot_storage;
}
/* called by the loader once, before it records the main executable's segments */
void __darling_maxprot_init(int on)
{
	dc_maxprot_storage.enabled = on != 0;
}
static struct dc_maxprot_table* dc_maxprot_table(void)
{
	return dc_maxprot_storage.enabled ? &dc_maxprot_storage : NULL;
}
#else
#include <_libkernel_init.h>
static struct dc_maxprot_table* dc_maxprot_shared;
static int dc_maxprot_looked_up;
static struct dc_maxprot_table* dc_maxprot_table(void)
{
	if (__atomic_load_n(&dc_maxprot_looked_up, __ATOMIC_ACQUIRE))
		return dc_maxprot_shared && dc_maxprot_shared->enabled ? dc_maxprot_shared : NULL;
	if (_darling_libkernel_functions == NULL || _darling_libkernel_functions->dyld_func_lookup == NULL)
		return NULL; /* too early: try again on the next call */
	void* (*get)(void) = NULL;
	_darling_libkernel_functions->dyld_func_lookup("__dyld_get_maxprot_table", (void**)&get);
	dc_maxprot_shared = get ? (struct dc_maxprot_table*) get() : NULL;
	__atomic_store_n(&dc_maxprot_looked_up, 1, __ATOMIC_RELEASE);
	return dc_maxprot_shared && dc_maxprot_shared->enabled ? dc_maxprot_shared : NULL;
}
#endif

static void dc_cpu_relax(void)
{
#if defined(__x86_64__) || defined(__i386__)
	__builtin_ia32_pause();
#elif defined(__aarch64__)
	__asm__ volatile("yield");
#endif
}

static void dc_maxprot_lock(struct dc_maxprot_table* t)
{
	while (__atomic_exchange_n(&t->lock, 1, __ATOMIC_ACQUIRE))
		dc_cpu_relax();
}

/* after a host fork, only the forking thread survives. If another
 * thread held the table lock when fork() ran, the child inherits it held and
 * would spin forever on its next table call. The forking thread is never
 * itself inside a table call here, so clearing the lock in the child releases
 * it safely. sys_fork calls this in the child. */
void __darling_maxprot_after_fork(void)
{
	struct dc_maxprot_table* t = dc_maxprot_table();
	if (t != NULL)
		__atomic_store_n(&t->lock, 0, __ATOMIC_RELEASE);
}

static void dc_maxprot_unlock(struct dc_maxprot_table* t)
{
	__atomic_store_n(&t->lock, 0, __ATOMIC_RELEASE);
}

static unsigned long dc_page_size(void)
{
	/* the kernel's page size; 4096 until the system library has set it up */
	return vm_page_size ? (unsigned long) vm_page_size : 4096UL;
}

/* The intersection of the maxima over [start, end); DC_MAXPROT_ALL where no
 * entry covers. Caller holds the lock. */
static int dc_maxprot_min_locked(struct dc_maxprot_table* t, unsigned long start, unsigned long end)
{
	int max = DC_MAXPROT_ALL;
	for (int i = 0; i < t->count; i++) {
		if (t->e[i].start >= end)
			break;
		if (t->e[i].end > start)
			max &= t->e[i].max;
	}
	return max;
}

/* Remove [start, end) from the table, splitting an entry that straddles it.
 * Caller holds the lock. Returns 0, or -1 if a split had no free slot (the
 * straddling entry is then dropped whole: fail open, never fail closed). */
static int dc_maxprot_clear_locked(struct dc_maxprot_table* t, unsigned long start, unsigned long end)
{
	int rc = 0;
	for (int i = 0; i < t->count; i++) {
		struct dc_maxprot_entry* e = &t->e[i];
		if (e->start >= end)
			break;
		if (e->end <= start)
			continue;
		if (e->start < start && e->end > end) {
			/* split into [e->start, start) and [end, e->end) */
			if (t->count >= DC_MAXPROT_CAP) {
				t->overflow = 1;
				rc = -1;
				goto drop;
			}
			for (int j = t->count; j > i + 1; j--)
				t->e[j] = t->e[j - 1];
			t->e[i + 1].start = end;
			t->e[i + 1].end = e->end;
			t->e[i + 1].max = e->max;
			e->end = start;
			t->count++;
			return 0;
		}
		if (e->start < start) {
			e->end = start;
			continue;
		}
		if (e->end > end) {
			e->start = end;
			break;
		}
drop:
		for (int j = i; j < t->count - 1; j++)
			t->e[j] = t->e[j + 1];
		t->count--;
		i--;
	}
	return rc;
}

/* Record [start, end) as capped at max (replacing what was there). */
static void dc_maxprot_set_locked(struct dc_maxprot_table* t, unsigned long start, unsigned long end, int max)
{
	dc_maxprot_clear_locked(t, start, end);
	if ((max & DC_MAXPROT_ALL) == DC_MAXPROT_ALL)
		return;
	if (t->count >= DC_MAXPROT_CAP) {
		t->overflow = 1;
		return;
	}
	int i = 0;
	while (i < t->count && t->e[i].start < start)
		i++;
	for (int j = t->count; j > i; j--)
		t->e[j] = t->e[j - 1];
	t->e[i].start = start;
	t->e[i].end = end;
	t->e[i].max = max & DC_MAXPROT_ALL;
	t->count++;
}

static void dc_round(unsigned long addr, unsigned long len, unsigned long* start, unsigned long* end)
{
	unsigned long page = dc_page_size();
	*start = addr & ~(page - 1);
	*end = (addr + len + page - 1) & ~(page - 1);
	if (*end < *start)
		*end = ~0UL & ~(page - 1);
}

/* 1 when the maximum protection is enforced (see above), else 0. */
int __darling_maxprot_enabled(void)
{
	return dc_maxprot_table() != NULL;
}

/* 1 if prot (VM_PROT_* bits) fits the maximum everywhere in the range. */
int __darling_maxprot_allows(unsigned long addr, unsigned long len, int prot)
{
	struct dc_maxprot_table* t = dc_maxprot_table();
	if (t == NULL || __atomic_load_n(&t->count, __ATOMIC_ACQUIRE) == 0 || len == 0)
		return 1;
	unsigned long start, end;
	dc_round(addr, len, &start, &end);
	dc_maxprot_lock(t);
	int max = dc_maxprot_min_locked(t, start, end);
	dc_maxprot_unlock(t);
	return (prot & DC_MAXPROT_ALL & ~max) == 0;
}

/* The intersection of the maxima over [addr, addr+len), as VM_PROT_* bits
 * (DC_MAXPROT_ALL where no entry caps). Lets a caller save a cap before
 * clearing it and put it back if its own change fails. */
int __darling_maxprot_get(unsigned long addr, unsigned long len)
{
	struct dc_maxprot_table* t = dc_maxprot_table();
	if (t == NULL || __atomic_load_n(&t->count, __ATOMIC_ACQUIRE) == 0 || len == 0)
		return DC_MAXPROT_ALL;
	unsigned long start, end;
	dc_round(addr, len, &start, &end);
	dc_maxprot_lock(t);
	int max = dc_maxprot_min_locked(t, start, end);
	dc_maxprot_unlock(t);
	return max;
}

/* Snapshot the caps overlapping [addr, addr+len), clipped to the range, into
 * out (up to cap). Returns the count, or -1 if more than cap entries overlap.
 * Lets a VM_PROT_COPY that clears the caps restore exactly the originals,
 * per subrange, if its own change then fails. */
int __darling_maxprot_save(unsigned long addr, unsigned long len, struct dc_maxprot_save* out, int cap)
{
	struct dc_maxprot_table* t = dc_maxprot_table();
	if (t == NULL || len == 0)
		return 0;
	unsigned long start, end;
	dc_round(addr, len, &start, &end);
	dc_maxprot_lock(t);
	int n = 0;
	for (int i = 0; i < t->count; i++) {
		if (t->e[i].start >= end)
			break;
		if (t->e[i].end <= start)
			continue;
		if (n >= cap) {
			dc_maxprot_unlock(t);
			return -1;
		}
		out[n].start = t->e[i].start < start ? start : t->e[i].start;
		out[n].end = t->e[i].end > end ? end : t->e[i].end;
		out[n].max = t->e[i].max;
		n++;
	}
	dc_maxprot_unlock(t);
	return n;
}

int __darling_shared_memory_possible = 0;

// Tells darlingserver that [addr, addr + len) no longer maps what it had recorded as shared there. A process that never
// mapped such memory has no records, and most processes never do; they unmap pages all the time, so the call is skipped.
static void forget_shared_memory(void* addr, unsigned long len)
{
	unsigned long page_mask = dc_page_size() - 1;

	if (!__atomic_load_n(&__darling_shared_memory_possible, __ATOMIC_ACQUIRE) || len > ~0ul - page_mask)
		return;
	dserver_rpc_unregister_shared_memory((uint64_t)(uintptr_t)addr, (len + page_mask) & ~page_mask);
}

/* Re-record saved caps (after __darling_maxprot_save + a failed change). */
void __darling_maxprot_load(const struct dc_maxprot_save* in, int count)
{
	struct dc_maxprot_table* t = dc_maxprot_table();
	if (t == NULL)
		return;
	dc_maxprot_lock(t);
	for (int i = 0; i < count; i++)
		dc_maxprot_set_locked(t, in[i].start, in[i].end, in[i].max);
	dc_maxprot_unlock(t);
}

/* The range was unmapped, replaced, or copied (VM_PROT_COPY): its maximum is
 * everything again. */
void __darling_maxprot_forget(unsigned long addr, unsigned long len)
{
	struct dc_maxprot_table* t = dc_maxprot_table();
	if (t == NULL || __atomic_load_n(&t->count, __ATOMIC_ACQUIRE) == 0 || len == 0)
		return;
	unsigned long start, end;
	dc_round(addr, len, &start, &end);
	dc_maxprot_lock(t);
	dc_maxprot_clear_locked(t, start, end);
	dc_maxprot_unlock(t);
}

/* Record a mapping's maximum as the loader sets it (the main executable's
 * segment maxprot). No check: this is how the range starts out. */
void __darling_maxprot_record(unsigned long addr, unsigned long len, int max)
{
	struct dc_maxprot_table* t = dc_maxprot_table();
	if (t == NULL || len == 0)
		return;
	unsigned long start, end;
	dc_round(addr, len, &start, &end);
	dc_maxprot_lock(t);
	dc_maxprot_set_locked(t, start, end, max);
	dc_maxprot_unlock(t);
}

/* mach_vm_protect(set_maximum = TRUE): the new maximum must not add any bit
 * to the current one anywhere in the range (XNU vm_map_protect). Returns 0
 * on success, -1 if it would raise the maximum. */
int __darling_maxprot_lower(unsigned long addr, unsigned long len, int new_max)
{
	struct dc_maxprot_table* t = dc_maxprot_table();
	if (t == NULL || len == 0)
		return 0;
	unsigned long start, end;
	dc_round(addr, len, &start, &end);
	dc_maxprot_lock(t);
	int max = dc_maxprot_min_locked(t, start, end);
	if ((new_max & DC_MAXPROT_ALL & ~max) != 0) {
		dc_maxprot_unlock(t);
		return -1;
	}
	dc_maxprot_set_locked(t, start, end, new_max);
	dc_maxprot_unlock(t);
	return 0;
}

/* After the maximum is lowered, XNU lowers the current protection of every
 * entry in the range to fit it (current &= max). The current protection of
 * each Linux VMA comes from PROCMAP_QUERY on /proc/self/maps (Linux 6.11+);
 * on an older kernel the current protection is left as it is. */
LINUX_ABI_BEGIN
struct dc_procmap_query {
	unsigned long long size, query_flags, query_addr, vma_start, vma_end, vma_flags, vma_page_size, vma_offset, inode;
	unsigned int dev_major, dev_minor, vma_name_size, build_id_size;
	unsigned long long vma_name_addr, build_id_addr;
};
LINUX_ABI_END
_Static_assert(sizeof(struct dc_procmap_query) == 104, "PROCMAP_QUERY ABI");
#define DC_PROCMAP_QUERY 0xC0686611ul
#define DC_PROCMAP_COVERING_OR_NEXT 0x10

static int prot_bsd_to_linux(int prot);

void __darling_maxprot_clamp_current(unsigned long addr, unsigned long len, int max)
{
	unsigned long start, end;
	if (len == 0)
		return;
	dc_round(addr, len, &start, &end);
#ifdef __NR_open
	long fd = LINUX_SYSCALL(__NR_open, "/proc/self/maps", 02000000 /* O_RDONLY | O_CLOEXEC */, 0);
#else
	long fd = LINUX_SYSCALL(__NR_openat, -100 /* AT_FDCWD */, "/proc/self/maps", 02000000 /* O_RDONLY | O_CLOEXEC */, 0);
#endif
	if (fd < 0)
		return;
	unsigned long at = start;
	while (at < end) {
		struct dc_procmap_query q;
		__builtin_memset(&q, 0, sizeof(q));
		q.size = sizeof(q);
		q.query_flags = DC_PROCMAP_COVERING_OR_NEXT;
		q.query_addr = at;
		if (LINUX_SYSCALL(__NR_ioctl, fd, DC_PROCMAP_QUERY, &q) < 0 || q.vma_start >= end)
			break;
		unsigned long lo = q.vma_start > start ? q.vma_start : start;
		unsigned long hi = q.vma_end < end ? q.vma_end : end;
		int cur = (int) (q.vma_flags & 7); /* readable/writable/executable = VM_PROT bits */
		int lowered = cur & max;
		if (lowered != cur)
			LINUX_SYSCALL3(__NR_mprotect, lo, hi - lo, prot_bsd_to_linux(lowered));
		at = q.vma_end;
	}
	LINUX_SYSCALL(__NR_close, fd);
}

static int prot_bsd_to_linux(int prot)
{
	int linux_prot = 0;

	if (prot & PROT_READ)
		linux_prot |= LINUX_PROT_READ;
	if (prot & PROT_WRITE)
		linux_prot |= LINUX_PROT_WRITE;
	if (prot & PROT_EXEC)
		linux_prot |= LINUX_PROT_EXEC;

	return linux_prot;
}

#if defined(__aarch64__) || defined(__arm64__)
#define DARWIN_ARM64_MMAP_LIMIT MACH_VM_MAX_ADDRESS_RAW
/* The header gives 63 GB when the build does not define the platform macro it tests. */
_Static_assert(DARWIN_ARM64_MMAP_LIMIT == 0x00007ffffe000000ULL, "not the macOS address limit");
#define LOW_VA_GRANULE 0x1000000ULL
#define LOW_VA_START 0x500000000ULL
/* XNU runs no arm64 program that leaves memory below this usable (bsd/kern/mach_loader.c).
 * Swift relies on it: it takes a smaller pointer for an enum case (SwiftShims/System.h). */
#define DARWIN_ARM64_MMAP_MIN 0x100000000ULL

static void* mmap_low(unsigned long len, int prot, int flags, int fd, long pos)
{
	/* Share the old Mach ANYWHERE fallback policy with direct BSD mappings. */
	static uintptr_t next_low_vm_addr = LOW_VA_START;
	uintptr_t span;
	int wrapped = 0;
	if (len > DARWIN_ARM64_MMAP_LIMIT - (LOW_VA_GRANULE - 1))
		return (void*)-LINUX_ENOMEM;
	span = (len + LOW_VA_GRANULE - 1) & ~(LOW_VA_GRANULE - 1);
	for (;;) {
		uintptr_t candidate = __atomic_load_n(&next_low_vm_addr, __ATOMIC_RELAXED);
		if (candidate >= DARWIN_ARM64_MMAP_LIMIT || span > DARWIN_ARM64_MMAP_LIMIT - candidate) {
			if (wrapped)
				return (void*)-LINUX_ENOMEM;
			/* Start over once, for ranges that were unmapped since.
			 * Test: darling/tests/mmap-range-reuse.c */
			wrapped = 1;
			__atomic_compare_exchange_n(&next_low_vm_addr, &candidate, LOW_VA_START,
					0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
			continue;
		}
		if (!__atomic_compare_exchange_n(&next_low_vm_addr, &candidate, candidate + span,
				0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
			continue;
		void* result = (void*)LINUX_SYSCALL6(__NR_mmap, (void*)candidate, len, prot,
				flags | LINUX_MAP_FIXED_NOREPLACE, fd, pos);
		if (result == (void*)candidate)
			return result;
		if (result == (void*)-LINUX_EEXIST)
			continue;
		if ((uintptr_t)result < (uintptr_t)-4096) {
			/* Older kernels can ignore NOREPLACE and treat candidate as a hint. */
			LINUX_SYSCALL2(__NR_munmap, result, len);
			return (void*)-LINUX_EINVAL;
		}
		return result;
	}
}
#endif

void* sys_mmap(void* start, unsigned long len, int prot, int flags, int fd, long long pos)
{
	int linux_prot;
	int linux_flags = 0;
	int shared_anonymous_fd = -1;
	unsigned long shared_anonymous_size = 0;
	void* ret;

	linux_prot = prot_bsd_to_linux(prot);

	if ((flags & (MAP_ANON | MAP_SHARED)) == (MAP_ANON | MAP_SHARED)) {
		unsigned long page_mask = dc_page_size() - 1;
		long truncated;

		if (len > ~0ul - page_mask)
			return (void*)(long)-EINVAL;
		shared_anonymous_size = (len + page_mask) & ~page_mask;

		shared_anonymous_fd = LINUX_SYSCALL(__NR_memfd_create,
			"darling-shared-anonymous", LINUX_MFD_CLOEXEC);
		if (shared_anonymous_fd < 0) {
			return (void*)(long)errno_linux_to_bsd(shared_anonymous_fd);
		}
#ifdef __NR_ftruncate64
		truncated = LINUX_SYSCALL(__NR_ftruncate64, shared_anonymous_fd,
			LL_ARG(shared_anonymous_size));
#else
		truncated = LINUX_SYSCALL(__NR_ftruncate, shared_anonymous_fd,
			LL_ARG(shared_anonymous_size));
#endif
		if (truncated < 0) {
			LINUX_SYSCALL(__NR_close, shared_anonymous_fd);
			return (void*)(long)errno_linux_to_bsd(truncated);
		}
		fd = shared_anonymous_fd;
		// MAP_ANON ignores the caller's file offset. The memfd used to implement
		// it must therefore always be mapped from its beginning.
		pos = 0;
	}

	// if (flags & MAP_32BIT)
	// 	linux_flags |= LINUX_MAP_32BIT;
	if ((flags & MAP_ANON) && shared_anonymous_fd < 0)
		linux_flags |= LINUX_MAP_ANONYMOUS;
	if (flags & MAP_FIXED)
		linux_flags |= LINUX_MAP_FIXED;
	if (flags & MAP_FIXED_NOREPLACE)
		linux_flags |= LINUX_MAP_FIXED_NOREPLACE;
	if (flags & MAP_SHARED)
		linux_flags |= LINUX_MAP_SHARED;
	if (flags & MAP_PRIVATE)
		linux_flags |= LINUX_MAP_PRIVATE;
	// XNU sets no memory aside when it maps: pages are committed as they are
	// touched, so a process can map far more than the machine has (an 8 GB Mac
	// maps 4 TB of read-write anonymous memory; observed on macOS 26.7.3, test:
	// tests/mmap-large-anonymous.c). Linux would refuse a mapping that it
	// thinks it can't back.
	linux_flags |= LINUX_MAP_NORESERVE;
	// if (flags & MAP_STACK)
	// 	linux_flags |= LINUX_MAP_STACK;

#if defined(__aarch64__) || defined(__arm64__)
	if ((linux_flags & (LINUX_MAP_FIXED | LINUX_MAP_FIXED_NOREPLACE)) &&
			((uintptr_t)start >= DARWIN_ARM64_MMAP_LIMIT || len > DARWIN_ARM64_MMAP_LIMIT - (uintptr_t)start))
		return (void*)(long)-EINVAL;

	/* Linux would grant a lower hint; vm_map_enter() (osfmk/vm/vm_map.c) raises it.
	 * libmalloc gives such hints. Test: darling/tests/mmap-low-hints.c */
	if (!(linux_flags & (LINUX_MAP_FIXED | LINUX_MAP_FIXED_NOREPLACE)) &&
			start != NULL && (uintptr_t)start < DARWIN_ARM64_MMAP_MIN)
		start = (void*)DARWIN_ARM64_MMAP_MIN;
#endif

#ifdef __NR_mmap2
#ifdef __i386__
	linux_flags |= LINUX_MAP_32BIT;
#endif
	ret = (void*) LINUX_SYSCALL6(__NR_mmap2, start, len, linux_prot, linux_flags, fd, pos / 4096);
#else
	ret = (void*) LINUX_SYSCALL6(__NR_mmap, start, len, linux_prot, linux_flags, fd, pos);
#endif

#if defined(__aarch64__) || defined(__arm64__)
	if (!(linux_flags & (LINUX_MAP_FIXED | LINUX_MAP_FIXED_NOREPLACE)) &&
			(uintptr_t)ret < (uintptr_t)-4096 &&
			((uintptr_t)ret >= DARWIN_ARM64_MMAP_LIMIT || len > DARWIN_ARM64_MMAP_LIMIT - (uintptr_t)ret)) {
		LINUX_SYSCALL2(__NR_munmap, ret, len);
		ret = mmap_low(len, linux_prot, linux_flags, fd, pos);
	}
#endif

	if ((unsigned long)ret > (unsigned long) -4096) {
		if (shared_anonymous_fd >= 0)
			LINUX_SYSCALL(__NR_close, shared_anonymous_fd);
		ret = (void*)(long) errno_linux_to_bsd((int) ret);
	} else if (shared_anonymous_fd >= 0) {
		if (flags & MAP_FIXED)
			forget_shared_memory(ret, shared_anonymous_size);
		__darling_note_shared_memory();
		int registered = dserver_rpc_register_shared_memory(shared_anonymous_fd,
			(uint64_t)(uintptr_t)ret, shared_anonymous_size);
		LINUX_SYSCALL(__NR_close, shared_anonymous_fd);
		if (registered < 0) {
			LINUX_SYSCALL(__NR_munmap, ret, len);
			ret = (void*)(long)errno_linux_to_bsd(registered);
		} else {
			__darling_maxprot_forget((unsigned long) ret, len);
		}
	} else {
		if (flags & MAP_FIXED)
			forget_shared_memory(ret, len);
		__darling_maxprot_forget((unsigned long) ret, len); /* a new mapping has the full maximum */
	}

	return ret;
}

long sys_munmap(void* addr, unsigned long len)
{
	int ret;

	ret = LINUX_SYSCALL2(__NR_munmap, addr, len);
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);
	else {
		forget_shared_memory(addr, len);
		__darling_maxprot_forget((unsigned long) addr, len);
	}

	return ret;
}

long sys_mprotect(void* addr, unsigned long len, int prot)
{
	int linux_prot, ret;

	/* XNU mprotect: a protection above the range's maximum is EACCES and
	 * nothing changes (vm_map_protect -> KERN_PROTECTION_FAILURE). */
	if (!__darling_maxprot_allows((unsigned long) addr, len, prot & (PROT_READ | PROT_WRITE | PROT_EXEC)))
		return -EACCES;

	linux_prot = prot_bsd_to_linux(prot);

	ret = LINUX_SYSCALL3(__NR_mprotect, addr, len, linux_prot);
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);

	return ret;
}

long sys_mincore(void* addr, unsigned long len, unsigned char* vec)
{
	unsigned long start = (unsigned long) addr;
	unsigned long end = start + len;
	int ret;

	// QUIRK: any address is accepted. The result covers the pages from the
	// one holding addr to the one holding the last byte of the range, one vec
	// entry per page, and a zero length succeeds without writing to vec;
	// Linux fails an address that is not page aligned with EINVAL. The man
	// page does not say either way. Evidence: black-box observation on
	// macOS 26.7.3, x86_64 and arm64 (tier 2).
	// Test: tests/src/mincore_unaligned.c (darling repository)
	if (len == 0)
		return 0;
	if (end > start)
	{
		addr = (void*) (start & ~4095UL);
		len = end - (unsigned long) addr;
	}

	ret = LINUX_SYSCALL3(__NR_mincore, addr, len, vec);
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);

	return ret;
}

#ifndef __NR_mlock2
#if defined(__x86_64__)
#define __NR_mlock2 325
#elif defined(__i386__)
#define __NR_mlock2 376
#elif defined(__aarch64__)
#define __NR_mlock2 284
#endif
#endif
#define LINUX_MLOCK_ONFAULT 1

long sys_mlock(void* addr, unsigned long len)
{
	int ret;

	ret = LINUX_SYSCALL2(__NR_mlock, addr, len);
	/* Linux mlock() populates the range and fails with ENOMEM on pages it
	 * cannot fault in, such as PROT_NONE pages or a guard page in the span;
	 * macOS 26.7.3 and 10.14.4 lock such a range (the pages are allocated, so
	 * ENOMEM does not apply). Lock-on-fault locks the same range without
	 * populating it. An unmapped range and the RLIMIT_MEMLOCK limit still fail
	 * with ENOMEM through mlock2 as well.
	 * Test: darling/tests/mlock-no-access-pages.c */
	if (ret == -LINUX_ENOMEM)
		ret = LINUX_SYSCALL3(__NR_mlock2, addr, len, LINUX_MLOCK_ONFAULT);
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);

	return ret;
}

long sys_munlock(void* addr, unsigned long len)
{
	int ret;

	ret = LINUX_SYSCALL2(__NR_munlock, addr, len);
	if (ret < 0)
		ret = errno_linux_to_bsd(ret);

	return ret;
}

int __darling_mseal_range(void* addr, unsigned long len, int prot)
{
	unsigned long page_mask = vm_page_size - 1;
	void* copy;
	long ret;

	if (vm_page_size == 0 || len == 0 || ((uintptr_t)addr & page_mask) != 0 ||
			len > ~0ul - page_mask || !(prot & PROT_READ) || (prot & PROT_WRITE))
		return -EINVAL;
	len = (len + page_mask) & ~page_mask;

	copy = sys_mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if ((uintptr_t)copy >= (uintptr_t)-4095)
		return (int)(intptr_t)copy;

	memcpy(copy, addr, len);

	ret = sys_mprotect(copy, len, prot);
	if (ret < 0)
		goto fail;

	// move the copy over the original mapping
	ret = LINUX_SYSCALL(__NR_mremap, copy, len, len, LINUX_MREMAP_MAYMOVE | LINUX_MREMAP_FIXED, addr);
	if (ret < 0 && ret >= -4095) {
		ret = errno_linux_to_bsd(ret);
		goto fail;
	}
	forget_shared_memory(addr, len);

	ret = LINUX_SYSCALL(__NR_mseal, addr, len, 0);
	if (ret < 0)
		return errno_linux_to_bsd(ret);
	return 0;

fail:
	sys_munmap(copy, len);
	return (int)ret;
}
