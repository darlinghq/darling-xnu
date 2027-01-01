#ifndef LINUX_MMAN_H
#define LINUX_MMAN_H

void* sys_mmap(void* start, unsigned long len, int prot, int flags, int fd, long long pos);
long sys_munmap(void* addr, unsigned long len);
long sys_mprotect(void* addr, unsigned long len, int prot);
long sys_mincore(void* addr, unsigned long len, unsigned char* vec);
long sys_mlock(void* addr, unsigned long len);
long sys_munlock(void* addr, unsigned long len);

/* maximum protection kept per range, XNU-style (see mman.c).
 * Protections are VM_PROT_* bits (READ 1, WRITE 2, EXECUTE 4). */
int __darling_maxprot_enabled(void);
void __darling_maxprot_init(int on);
int __darling_maxprot_allows(unsigned long addr, unsigned long len, int prot);
int __darling_maxprot_get(unsigned long addr, unsigned long len);
/* One saved cap entry (see __darling_maxprot_save/load). */
struct dc_maxprot_save { unsigned long start, end; int max; };
int __darling_maxprot_save(unsigned long addr, unsigned long len, struct dc_maxprot_save* out, int cap);
void __darling_maxprot_load(const struct dc_maxprot_save* in, int count);
void __darling_maxprot_forget(unsigned long addr, unsigned long len);
void __darling_maxprot_record(unsigned long addr, unsigned long len, int max);
int __darling_maxprot_lower(unsigned long addr, unsigned long len, int new_max);
void __darling_maxprot_clamp_current(unsigned long addr, unsigned long len, int max);
void __darling_maxprot_after_fork(void);

/* Whether darlingserver may know of shared memory in this process: set before
 * the process maps memory that the server can record as shared (a shared
 * anonymous mapping, or a shared file mapping made for the server). Until then
 * unmapping has nothing to tell the server. Inherited across fork. */
extern int __darling_shared_memory_possible;

static inline void __darling_note_shared_memory(void)
{
	__atomic_store_n(&__darling_shared_memory_possible, 1, __ATOMIC_RELEASE);
}

#endif // LINUX_MMAN_H
