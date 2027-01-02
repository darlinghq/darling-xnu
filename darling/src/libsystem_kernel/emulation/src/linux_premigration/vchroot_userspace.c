
#ifdef TEST
#	define _GNU_SOURCE
#endif
#include <darling/emulation/xnu_syscall/bsd/helper/xattr/appledouble.h>
#include <darling/emulation/linux_premigration/vchroot_expand.h>
#include "name_equivalence.h"
#ifdef TEST
#	include <strings.h>
#	include <locale.h>
#	include <unistd.h>
#	include <sys/stat.h>
#	include <sys/syscall.h>
#	include <stdio.h>
#	include <stdbool.h>
#	include <stdlib.h>
#	include <string.h>
#	include <errno.h>
#	include <dirent.h>
#	include <fcntl.h>

#	define LINUX_SYSCALL(...) ({ int __rv = syscall(__VA_ARGS__); if (__rv == -1) __rv = -errno; __rv; })
#	define LINUX_AT_FDCWD AT_FDCWD
#	define LC_C_LOCALE vch_c_locale()
#	define LINUX_ENOENT ENOENT
#	define LINUX_ELOOP ELOOP
#	define LINUX_EXDEV EXDEV
#	define LINUX_ENAMETOOLONG ENAMETOOLONG

#	define LINUX_S_IFMT S_IFMT
#	define LINUX_S_IFLNK S_IFLNK

#	define LINUX_O_RDONLY O_RDONLY

#	define __simple_sprintf sprintf
#	define linux_dirent64 dirent
#	define LINUX_ABI_BEGIN
#	define LINUX_ABI_END
typedef struct stat stat_t;
static locale_t vch_c_locale(void)
{
	static locale_t loc;
	if (!loc)
		loc = newlocale(LC_ALL_MASK, "C", (locale_t)0);
	return loc;
}
#else
#	include <stdbool.h>
#   include <stddef.h>

#	include <darling/emulation/xnu_syscall/bsd/impl/fcntl/open.h>
#	include <darling/emulation/common/base.h>
#	include <darling/emulation/common/linux_abi.h>
#	include <darling/emulation/other/mach/lkm.h>
#	include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#	include <darling/emulation/common/simple.h>
#	include <darling/emulation/conversion/dirent/getdirentries.h>
#	include <darling/emulation/conversion/errno.h>
#	include <darling/emulation/conversion/fcntl/open.h>
#	include <darling/emulation/conversion/duct_errno.h>
#	include <darling/emulation/conversion/stat/common.h>
#	include <darling/emulation/xnu_syscall/bsd/impl/dirent/getdirentries.h>
#	include <darling/emulation/conversion/common_at.h>
#	include <darling/emulation/common/xsym.h>

#include <darlingserver/rpc.h>

typedef struct linux_stat stat_t;

struct _xlocale;
typedef struct _xlocale* locale_t;

#define LC_C_LOCALE ((locale_t)NULL)

extern __SIZE_TYPE__ strlen(const char* s);
extern char* strcpy(char* dest, const char* src);
extern int strcmp(const char* str1, const char* str2);
extern int strncmp(const char* str1, const char* str2, __SIZE_TYPE__ n);
extern int strncasecmp_l(const char* str1, const char* str2, __SIZE_TYPE__ n, locale_t locale);
extern char* strcat(char* dest, const char* src);
extern char *strchr(const char *s, int c);
extern __SIZE_TYPE__ strcspn(const char* s, const char* reject);
extern void *memcpy(void *dest, const void *src, __SIZE_TYPE__ n);
extern void* memmove(void* dest, const void* src, __SIZE_TYPE__ n);
extern int memcmp(const void* dest, const void* src, __SIZE_TYPE__ n);
extern void* memset(void* dest, int c, __SIZE_TYPE__ n);

#define LINUX_S_IFMT 00170000
#define LINUX_S_IFLNK 0120000

#endif

#include <stdint.h>

static bool next_component(const char* from, const char** end);

static char prefix_path[4096] = {0}; // MUST NOT end with '/'
static int prefix_path_len = -1;

static const char EXIT_PATH[] = "/Volumes/SystemRoot";

#ifndef TEST
#define icase_enabled true
#else
static bool icase_enabled = true;
#endif

#ifndef TEST
#include <darling/emulation/linux_premigration/ext/sys/linux_time.h>
#else
#include <time.h>
#endif

#define ICASE_CACHE_SETS 256
#define ICASE_CACHE_WAYS 4
#define ICASE_NAME_MAX 256

struct icase_cache_entry {
	uint64_t dev;
	uint64_t ino;
	uint64_t mtime_sec;
	uint64_t mtime_nsec;
	uint64_t ctime_sec;
	uint64_t ctime_nsec;
	int64_t size;
	uint64_t nlink;
	uint32_t hash;
	uint32_t last_used;
	uint16_t stored_len;
	bool valid;
	bool found;
	char key_name[ICASE_NAME_MAX];
	char stored_name[ICASE_NAME_MAX];
};

static struct icase_cache_entry icase_cache[ICASE_CACHE_SETS][ICASE_CACHE_WAYS];
static volatile int icase_cache_lock = 0;
static uint32_t icase_cache_clock = 0;

static inline bool icase_trylock_bounded(void)
{
	for (int iter = 0; iter < 1024; iter++) {
		if (__atomic_exchange_n(&icase_cache_lock, 1, __ATOMIC_ACQUIRE) == 0)
			return true;
#if defined(__aarch64__)
		__asm__ volatile("yield" ::: "memory");
#elif defined(__x86_64__) || defined(__i386__)
		__asm__ volatile("pause" ::: "memory");
#endif
	}
	return false;
}

static inline void icase_unlock(void)
{
	__atomic_store_n(&icase_cache_lock, 0, __ATOMIC_RELEASE);
}

static inline uint32_t icase_hash_key(uint64_t dev, uint64_t ino, const char* name)
{
	uint64_t h = 14695981039346656037ULL;
	h ^= dev;
	h *= 1099511628211ULL;
	h ^= ino;
	h *= 1099511628211ULL;
	for (const unsigned char* p = (const unsigned char*)name; *p; p++) {
		unsigned char c = *p;
		if (c >= 'A' && c <= 'Z')
			c += 'a' - 'A';
		h ^= c;
		h *= 1099511628211ULL;
	}
	return (uint32_t)(h ^ (h >> 32));
}

static inline void stat_get_meta(const stat_t* st, uint64_t* m_sec, uint64_t* m_nsec,
                                 uint64_t* c_sec, uint64_t* c_nsec,
                                 int64_t* size, uint64_t* nlink)
{
#ifdef TEST
	*m_sec = (uint64_t)st->st_mtim.tv_sec;
	*m_nsec = (uint64_t)st->st_mtim.tv_nsec;
	*c_sec = (uint64_t)st->st_ctim.tv_sec;
	*c_nsec = (uint64_t)st->st_ctim.tv_nsec;
#else
	*m_sec = (uint64_t)st->st_mtime;
	*m_nsec = (uint64_t)st->st_mtime_nsec;
	*c_sec = (uint64_t)st->st_ctime;
	*c_nsec = (uint64_t)st->st_ctime_nsec;
#endif
	*size = (int64_t)st->st_size;
	*nlink = (uint64_t)st->st_nlink;
}

static inline bool icase_dir_settled(uint64_t mtime_sec)
{
	struct timespec now;
#ifdef TEST
	if (clock_gettime(CLOCK_REALTIME, &now) != 0)
		return false;
#else
	if (__darling_vdso_clock_gettime(0 /* CLOCK_REALTIME */, &now) != 0) {
		if (LINUX_SYSCALL(__NR_clock_gettime, 0 /* CLOCK_REALTIME */, &now) < 0)
			return false;
	}
#endif
	return now.tv_sec >= 0 && (uint64_t)now.tv_sec >= mtime_sec &&
	       ((uint64_t)now.tv_sec - mtime_sec) >= 2;
}

/* Directory index. The per-name cache above holds ICASE_CACHE_SETS * ICASE_CACHE_WAYS answers, so a program that
 * looks up more distinct names than that in one big directory (thousands of asset files, each spelled differently from
 * the file) never hits it and scans the directory, 12 getdents calls for 5000 entries, on every lookup. A directory
 * that has been scanned ICASE_INDEX_AFTER_SCANS times without changing is therefore read once into an index of its
 * names, which answers every later lookup in it, found or missing, with no system call. It is checked against the
 * directory's attributes exactly as the per-name cache is, and only settled directories get one. */
#ifndef ICASE_ARENA_BYTES
#define ICASE_ARENA_BYTES (4u << 20)
#endif
#define ICASE_INDEX_SLOTS 4
#define ICASE_INDEX_AFTER_SCANS 8
#define ICASE_SCAN_TRACKED 8
#define ICASE_NEVER 0xFFFFFFFFu

struct icase_dir_meta {
	uint64_t dev, ino, mtime_sec, mtime_nsec, ctime_sec, ctime_nsec;
	int64_t size;
	uint64_t nlink;
};

/* The names of one directory in directory order: records {next in chain, name length, name} laid end to end in the
 * arena, chained by the hash of the name with ASCII case folded. Names that are not ASCII can be equivalent to
 * several spellings, so they share one chain that every lookup walks. Offsets are into icase_arena; 0 is none. */
struct icase_dir_index {
	struct icase_dir_meta meta;
	uint32_t buckets, nbuckets, nonascii, last_used;
	bool valid;
};

struct icase_rec {
	uint32_t next;
	uint16_t len;
	char name[];
};

static struct icase_dir_index icase_indexes[ICASE_INDEX_SLOTS];
static char icase_arena[ICASE_ARENA_BYTES] __attribute__((aligned(8)));
static uint32_t icase_arena_top = 8;
static struct { struct icase_dir_meta meta; uint32_t scans; } icase_scan_counts[ICASE_SCAN_TRACKED];
static uint32_t icase_scan_next;

#define ICASE_REC(off) ((struct icase_rec*)(icase_arena + (off)))

static void icase_meta_get(const stat_t* st, struct icase_dir_meta* m)
{
	m->dev = (uint64_t)st->st_dev;
	m->ino = (uint64_t)st->st_ino;
	stat_get_meta(st, &m->mtime_sec, &m->mtime_nsec, &m->ctime_sec, &m->ctime_nsec, &m->size, &m->nlink);
}

static inline bool icase_meta_same(const struct icase_dir_meta* a, const struct icase_dir_meta* b)
{
	return memcmp(a, b, sizeof(*a)) == 0;
}

static bool icase_is_ascii(const char* s)
{
	for (; *s; s++) {
		if ((unsigned char)*s >= 0x80)
			return false;
	}
	return true;
}

static void icase_index_reset_locked(void)
{
	for (int i = 0; i < ICASE_INDEX_SLOTS; i++)
		icase_indexes[i].valid = false;
	icase_arena_top = 8;
}

/* Answers a lookup from the index of the directory `meta` describes, with the lock held. false: no usable index (or a
 * name that is not ASCII), so ask the per-name cache and the directory. */
static bool icase_index_lookup_locked(const struct icase_dir_meta* meta, const char* comp,
                                      bool* out_found, char* out_name, uint16_t* out_len)
{
	for (int i = 0; i < ICASE_INDEX_SLOTS; i++) {
		struct icase_dir_index* ix = &icase_indexes[i];
		if (!ix->valid || ix->meta.dev != meta->dev || ix->meta.ino != meta->ino)
			continue;
		if (!icase_meta_same(&ix->meta, meta)) {
			ix->valid = false;
			return false;
		}
		if (!icase_is_ascii(comp))
			return false;

		/* the first match in directory order, as a scan would find */
		uint32_t best = 0;
		const uint32_t* buckets = (const uint32_t*)(icase_arena + ix->buckets);
		uint32_t chains[2] = { buckets[icase_hash_key(0, 0, comp) & (ix->nbuckets - 1)], ix->nonascii };
		for (int c = 0; c < 2; c++) {
			for (uint32_t o = chains[c]; o; o = ICASE_REC(o)->next) {
				if ((best == 0 || o < best) && darling_names_equivalent(ICASE_REC(o)->name, comp))
					best = o;
			}
		}
		ix->last_used = ++icase_cache_clock;
		*out_found = best != 0;
		if (best) {
			*out_len = ICASE_REC(best)->len;
			memcpy(out_name, ICASE_REC(best)->name, ICASE_REC(best)->len + 1);
		}
		return true;
	}
	return false;
}

/* Sets the scan count of the directory (not one marked ICASE_NEVER), with the lock held */
static void icase_scan_count_set_locked(const struct icase_dir_meta* meta, uint32_t count)
{
	for (int i = 0; i < ICASE_SCAN_TRACKED; i++) {
		if (icase_meta_same(&icase_scan_counts[i].meta, meta) && icase_scan_counts[i].scans != ICASE_NEVER)
			icase_scan_counts[i].scans = count;
	}
}

/* Counts a scan of the directory and says whether it should be indexed now */
static bool icase_index_wanted(const stat_t* dir_st)
{
	struct icase_dir_meta meta;
	icase_meta_get(dir_st, &meta);
	if (!icase_dir_settled(meta.mtime_sec) || !icase_trylock_bounded())
		return false;
	struct icase_dir_meta* slot = NULL;
	uint32_t* scans = NULL;
	for (int i = 0; i < ICASE_SCAN_TRACKED && !slot; i++) {
		if (icase_meta_same(&icase_scan_counts[i].meta, &meta)) {
			slot = &icase_scan_counts[i].meta;
			scans = &icase_scan_counts[i].scans;
		}
	}
	if (!slot) {
		int i = icase_scan_next++ % ICASE_SCAN_TRACKED;
		icase_scan_counts[i].meta = meta;
		icase_scan_counts[i].scans = 0;
		scans = &icase_scan_counts[i].scans;
	}
	bool wanted = false;
	if (*scans != ICASE_NEVER) {
		*scans += 1;
		wanted = *scans >= ICASE_INDEX_AFTER_SCANS;
	}
	icase_unlock();
	return wanted;
}

/* Reads the directory into an index, replacing the least recently used one. The lock is held while the directory is
 * read, so lookups from other threads in the meantime scan the directory themselves. The directory's attributes were
 * taken before it is read: a change in between shows in them at the next lookup, which then drops the index. If the
 * names do not fit in what is left of the arena, the other indexes are dropped to make room for the next attempt. */
__attribute__((noinline))
static bool icase_index_build(const char* parent_dir, const stat_t* dir_st)
{
	struct icase_dir_meta meta;
	icase_meta_get(dir_st, &meta);
#if defined(__NR_open)
	int dfd = LINUX_SYSCALL(__NR_open, parent_dir, LINUX_O_RDONLY);
#else
	int dfd = LINUX_SYSCALL(__NR_openat, LINUX_AT_FDCWD, parent_dir, LINUX_O_RDONLY);
#endif
	if (dfd < 0)
		return false;
	if (!icase_trylock_bounded()) {
		LINUX_SYSCALL(__NR_close, dfd);
		return false;
	}

	char dirents[8192];
	const uint32_t start = icase_arena_top;
	uint32_t top = start, nrecs = 0;
	int dlen;
	bool ok = true, overflow = false;
	while (ok && (dlen = LINUX_SYSCALL(__NR_getdents64, dfd, dirents, sizeof(dirents))) != 0) {
		if (dlen < 0) {
			ok = false;
			break;
		}
		for (int pos = 0; pos < dlen; ) {
			struct linux_dirent64* de = (struct linux_dirent64*) &dirents[pos];
			const size_t len = strlen(de->d_name);
			const uint32_t size = (uint32_t)((sizeof(struct icase_rec) + len + 1 + 3) & ~(size_t)3);
			if (len >= ICASE_NAME_MAX || top + size > ICASE_ARENA_BYTES) {
				ok = false;
				overflow = true;
				break;
			}
			struct icase_rec* r = ICASE_REC(top);
			r->next = 0;
			r->len = (uint16_t)len;
			memcpy(r->name, de->d_name, len + 1);
			top += size;
			nrecs++;
			pos += de->d_reclen;
		}
	}
	LINUX_SYSCALL(__NR_close, dfd);

	uint32_t nbuckets = 16;
	while (nbuckets < 2 * nrecs)
		nbuckets *= 2;
	if (ok && top + nbuckets * sizeof(uint32_t) > ICASE_ARENA_BYTES)
		ok = false, overflow = true;
	if (!ok) {
		/* Count the scans again, so that a directory that cannot be read, or is read again and again, is not read
		 * at every lookup */
		icase_scan_count_set_locked(&meta, overflow && start <= 8 ? ICASE_NEVER : 0);
		if (overflow && start > 8)
			icase_index_reset_locked(); // room for a retry once the directory is asked about again
		icase_unlock();
		return false;
	}

	uint32_t* buckets = (uint32_t*)(icase_arena + top);
	memset(buckets, 0, nbuckets * sizeof(uint32_t));
	/* the directory's own slot, else a free one, else the least recently used */
	struct icase_dir_index* ix = NULL;
	for (int i = 0; i < ICASE_INDEX_SLOTS; i++) {
		struct icase_dir_index* e = &icase_indexes[i];
		if (e->valid && e->meta.dev == meta.dev && e->meta.ino == meta.ino) {
			ix = e;
			break;
		}
		if (!ix || (ix->valid && (!e->valid || e->last_used < ix->last_used)))
			ix = e;
	}
	ix->nonascii = 0;
	for (uint32_t o = start; o < top; ) {
		struct icase_rec* r = ICASE_REC(o);
		uint32_t* head = icase_is_ascii(r->name) ? &buckets[icase_hash_key(0, 0, r->name) & (nbuckets - 1)] : &ix->nonascii;
		r->next = *head;
		*head = o;
		o += (uint32_t)((sizeof(struct icase_rec) + r->len + 1 + 3) & ~(size_t)3);
	}
	ix->meta = meta;
	ix->buckets = top;
	ix->nbuckets = nbuckets;
	ix->last_used = ++icase_cache_clock;
	ix->valid = true;
	icase_arena_top = top + nbuckets * sizeof(uint32_t);
	icase_scan_count_set_locked(&meta, 0); // evicted and asked about again: not at once
	icase_unlock();
	return true;
}

void vchroot_icase_postfork_child(void)
{
	for (int s = 0; s < ICASE_CACHE_SETS; s++) {
		for (int w = 0; w < ICASE_CACHE_WAYS; w++)
			icase_cache[s][w].valid = false;
	}
	icase_cache_clock = 0;
	icase_index_reset_locked();
	memset(icase_scan_counts, 0, sizeof(icase_scan_counts));
	__atomic_store_n(&icase_cache_lock, 0, __ATOMIC_RELEASE);
}

static bool icase_cache_lookup(const stat_t* dir_st, const char* comp,
                               bool* out_found, char* out_name, uint16_t* out_len)
{
	uint64_t m_sec, m_nsec, c_sec, c_nsec, nlink;
	int64_t size;
	stat_get_meta(dir_st, &m_sec, &m_nsec, &c_sec, &c_nsec, &size, &nlink);
	uint64_t dev = (uint64_t)dir_st->st_dev;
	uint64_t ino = (uint64_t)dir_st->st_ino;
	uint32_t hash = icase_hash_key(dev, ino, comp);
	uint32_t set = hash & (ICASE_CACHE_SETS - 1);
	bool hit = false;

	if (!icase_trylock_bounded())
		return false;
	struct icase_dir_meta meta;
	icase_meta_get(dir_st, &meta);
	if (icase_index_lookup_locked(&meta, comp, out_found, out_name, out_len)) {
		icase_unlock();
		return true;
	}
	for (int w = 0; w < ICASE_CACHE_WAYS; w++) {
		struct icase_cache_entry* e = &icase_cache[set][w];
		if (!e->valid || e->hash != hash || e->dev != dev || e->ino != ino)
			continue;
		if (e->mtime_sec != m_sec || e->mtime_nsec != m_nsec ||
		    e->ctime_sec != c_sec || e->ctime_nsec != c_nsec ||
		    e->size != size || e->nlink != nlink) {
			e->valid = false;
			continue;
		}
		if (darling_names_equivalent(e->key_name, comp)) {
			e->last_used = ++icase_cache_clock;
			*out_found = e->found;
			if (e->found) {
				*out_len = e->stored_len;
				memcpy(out_name, e->stored_name, e->stored_len + 1);
			}
			hit = true;
			break;
		}
	}
	icase_unlock();
	return hit;
}

static void icase_cache_insert(const stat_t* dir_st, const char* comp, size_t comp_len,
                               bool found, const char* stored_name, size_t stored_len)
{
	if (comp_len == 0 || comp_len >= ICASE_NAME_MAX)
		return;
	if (found && stored_len >= ICASE_NAME_MAX)
		return;

	uint64_t m_sec, m_nsec, c_sec, c_nsec, nlink;
	int64_t size;
	stat_get_meta(dir_st, &m_sec, &m_nsec, &c_sec, &c_nsec, &size, &nlink);

	/* Only remember answers about a directory that has not changed for 2
	 * seconds. The modification time is the only thing that tells a later
	 * lookup that an entry was added, removed or renamed, and it advances in
	 * coarse steps (a few milliseconds), so a change made right after an answer
	 * was cached can leave every recorded attribute as it was. That would keep
	 * a name missing that has just been created (a negative answer), or keep a
	 * name that has just been replaced by another spelling of it (a positive
	 * one). Once the directory is older than the clock's step, any later change
	 * gives it a different time. */
	if (!icase_dir_settled(m_sec))
		return;

	uint64_t dev = (uint64_t)dir_st->st_dev;
	uint64_t ino = (uint64_t)dir_st->st_ino;
	uint32_t hash = icase_hash_key(dev, ino, comp);
	uint32_t set = hash & (ICASE_CACHE_SETS - 1);

	if (!icase_trylock_bounded())
		return;
	int victim = 0;
	uint32_t oldest = UINT32_MAX;
	for (int w = 0; w < ICASE_CACHE_WAYS; w++) {
		struct icase_cache_entry* e = &icase_cache[set][w];
		if (!e->valid) {
			victim = w;
			break;
		}
		if (e->hash == hash && e->dev == dev && e->ino == ino &&
		    darling_names_equivalent(e->key_name, comp)) {
			victim = w;
			break;
		}
		if (e->last_used < oldest) {
			oldest = e->last_used;
			victim = w;
		}
	}

	struct icase_cache_entry* dst = &icase_cache[set][victim];
	dst->dev = dev;
	dst->ino = ino;
	dst->mtime_sec = m_sec;
	dst->mtime_nsec = m_nsec;
	dst->ctime_sec = c_sec;
	dst->ctime_nsec = c_nsec;
	dst->size = size;
	dst->nlink = nlink;
	dst->hash = hash;
	dst->last_used = ++icase_cache_clock;
	dst->valid = true;
	dst->found = found;
	memcpy(dst->key_name, comp, comp_len + 1);
	if (found) {
		dst->stored_len = (uint16_t)stored_len;
		memcpy(dst->stored_name, stored_name, stored_len + 1);
	} else {
		dst->stored_len = 0;
	}
	icase_unlock();
}

__attribute__((noinline))
static bool icase_scan_dir_linear(const char* parent_dir, const stat_t* parent_st, int parent_status,
                                  const char* comp, size_t comp_len,
                                  char* out_name, size_t out_cap, int* out_len);

/* Not one function with the scan, whose 8 KiB buffer would then sit under the index build's */
static bool icase_scan_dir(const char* parent_dir, const stat_t* parent_st, int parent_status,
                           const char* comp, size_t comp_len,
                           char* out_name, size_t out_cap, int* out_len)
{
	if (parent_status == 0 && icase_is_ascii(comp) && icase_index_wanted(parent_st) && icase_index_build(parent_dir, parent_st)) {
		bool found = false;
		char name[ICASE_NAME_MAX];
		uint16_t len = 0;
		if (icase_cache_lookup(parent_st, comp, &found, name, &len)) {
			if (!found || (size_t)len + 2 > out_cap)
				return false;
			memcpy(out_name, name, (size_t)len + 1);
			*out_len = len;
			return true;
		}
	}

	return icase_scan_dir_linear(parent_dir, parent_st, parent_status, comp, comp_len, out_name, out_cap, out_len);
}

__attribute__((noinline))
static bool icase_scan_dir_linear(const char* parent_dir, const stat_t* parent_st, int parent_status,
                                  const char* comp, size_t comp_len,
                                  char* out_name, size_t out_cap, int* out_len)
{
#if defined(__NR_open)
	int dfd = LINUX_SYSCALL(__NR_open, parent_dir, LINUX_O_RDONLY);
#else
	int dfd = LINUX_SYSCALL(__NR_openat, LINUX_AT_FDCWD, parent_dir, LINUX_O_RDONLY);
#endif
	if (dfd < 0)
		return false;

	char dirents[8192]; // 8KB buffer space for struct linux_dirent64 entries
	int dlen;
	bool matched = false;

	while ((dlen = LINUX_SYSCALL(__NR_getdents64, dfd, dirents, sizeof(dirents))) > 0)
	{
		int pos = 0;
		while (pos < dlen)
		{
			struct linux_dirent64* de = (struct linux_dirent64*) &dirents[pos];
			if (darling_names_equivalent(de->d_name, comp))
			{
				const int stored_len = strlen(de->d_name);
				if ((size_t)stored_len + 2 <= out_cap) {
					if (parent_status == 0)
						icase_cache_insert(parent_st, comp, comp_len, true, de->d_name, (size_t)stored_len);
					memcpy(out_name, de->d_name, (size_t)stored_len + 1);
					*out_len = stored_len;
					matched = true;
				}
				goto out;
			}
			pos += de->d_reclen;
		}
	}
	if (dlen == 0 && parent_status == 0)
		icase_cache_insert(parent_st, comp, comp_len, false, "", 0);

out:
	LINUX_SYSCALL(__NR_close, dfd);
	return matched;
}

// Symbolic links followed in one lookup, counted over the whole path (nested or not, the links in the directories
// leading to it included). macOS follows 32 (MAXSYMLINKS in <sys/param.h>) and fails the 33rd with ELOOP: black-box
// observation on macOS 26.7.3 and Mac OS X 10.14.4, where a path through a link to "." resolves when it goes through
// it 32 times from /private/tmp, or 31 times from /tmp (itself a link), and gives ELOOP one time more.
// Test: darling/tests/vchroot-eloop.c.
static const int MAX_SYMLINKS_FOLLOWED = 32;

struct context
{
	const char* current_root;
	int current_root_len;

	char current_path[4096];
	int current_path_len;

	int symlinks_followed;
	bool unknown_component;
	bool follow;

	unsigned int strict; // VCHROOT_STRICT bits of the request
	int depth;           // components ".." may pop, for VCHROOT_RESOLVE_BENEATH
	int start_len;       // see struct vchroot_expand_args
};

static int vchroot_run(const char* path, struct context* ctxt);
static bool vch_is_mount_link(const char* guest_path, const char* target);

static int vch_lstat(const char* path, stat_t* st)
{
	// struct linux_stat has the stat64 layout on i386, so
	// prefer lstat64 there; the older lstat fills a smaller
	// struct and st_mode would be read from the wrong offset.
#if defined(__NR_lstat64)
	return LINUX_SYSCALL(__NR_lstat64, path, st);
#elif defined(__NR_lstat)
	return LINUX_SYSCALL(__NR_lstat, path, st);
#elif __NR_newfstatat
	return LINUX_SYSCALL(__NR_newfstatat, LINUX_AT_FDCWD, path, st, LINUX_AT_SYMLINK_NOFOLLOW);
#else
	return LINUX_SYSCALL(__NR_fstatat64, LINUX_AT_FDCWD, path, st, LINUX_AT_SYMLINK_NOFOLLOW);
#endif
}

static void vch_prefix_fd_reset(void);

#ifndef TEST
// a regular file of the size of an XSym file; Example (#bybylang): fn maybe_xsym(st) { st is regular and st.size == 1067 }
static bool maybe_xsym_link(const stat_t* st)
{
	return (st->st_mode & LINUX_S_IFMT) == 0100000 && st->st_size == XSYM_FILE_SIZE;
}

// the target, relative to the current directory; Example (#bybylang): fn read_link(path) { xsym.read(path) }
static int read_xsym_link(const char* path, char* buf, int bufsize)
{
	return xsym_read(LINUX_AT_FDCWD, path, buf, bufsize);
}
#else
static bool maybe_xsym_link(const stat_t* st)
{
	(void) st;
	return false;
}

static int read_xsym_link(const char* path, char* buf, int bufsize)
{
	(void) path; (void) buf; (void) bufsize;
	return -LINUX_ENOENT;
}
#endif

#ifndef TEST
VISIBLE
#endif
int __darling_vchroot(int dfd)
{
	int rv;

#ifndef TEST
	rv = errno_linux_to_bsd(dserver_rpc_vchroot(dfd));
	if (rv != 0)
		return rv;
#endif

	char buf[50];

	__simple_sprintf(buf, "/proc/self/fd/%d", dfd);

	#if defined(__NR_readlink)
		rv = LINUX_SYSCALL(__NR_readlink, buf, prefix_path, sizeof(prefix_path) - 1);
	#else
		rv = LINUX_SYSCALL(__NR_readlinkat, LINUX_AT_FDCWD, buf, prefix_path, sizeof(prefix_path) - 1);
	#endif
	prefix_path[rv] = '\0';
	prefix_path_len = rv;
	vch_prefix_fd_reset();

	return 0;
}

#ifndef TEST
VISIBLE
int __darling_vchroot_expand(const char* path, char* out)
{
	struct vchroot_expand_args a = {
		.dfd = -100,
		.flags = 0
	};

	strcpy(a.path, path);

	int rv = vchroot_expand(&a);

	strcpy(out, a.path);
	return rv;
}
#endif

#ifndef TEST
static void init_vchroot_path(void)
{
	uint64_t tmp_len;
	int code = dserver_rpc_vchroot_path(prefix_path, sizeof(prefix_path), &tmp_len);
	if (code < 0) {
		__simple_kprintf("Failed to get vchroot path: %d\n", code);
		__simple_abort();
	}

	prefix_path_len = (int)tmp_len;
}
#endif

// Fast path. The walk below lstat()s every component of every path, which is a long series of lookups in the prefix's
// overlay for a deep path. openat2() resolves the whole path in the kernel with the same meaning: RESOLVE_IN_ROOT on a
// descriptor of the prefix makes absolute symlinks resolve inside the prefix, as the walk does. Paths into the real
// root (/Volumes/SystemRoot/...) are resolved with RESOLVE_NO_SYMLINKS (the walk resolves an absolute symlink there
// inside the prefix, the kernel would not). The fast path only answers paths that exist, and leaves everything else to
// the walk: "..", /proc, a nested /Volumes/SystemRoot, a result inside the prefix's /proc or /Volumes/SystemRoot
// mounts, and every error, including a dangling link. A missing component is vchroot_fast_missing()'s.
// It differs from the walk in one way: the kernel follows up to 40 symbolic links in one lookup where the walk, as
// macOS, gives up after 32, so a path that follows 33 to 40 links translates here. A path of more than 40 links fails
// in the kernel and goes to the walk, which gives ELOOP. Following links here keeps the paths that go through one
// (/etc, /tmp, a framework's Resources) on the fast path. Nothing is cached, so nothing goes stale.
#ifdef TEST
#define VCH_O_PATH O_PATH
#define VCH_O_DIRECTORY O_DIRECTORY
#define VCH_O_NOFOLLOW O_NOFOLLOW
#define VCH_O_CLOEXEC O_CLOEXEC
#else
#define VCH_O_PATH 010000000 // the same on every architecture Darling runs on
#define VCH_O_DIRECTORY LINUX_O_DIRECTORY
#define VCH_O_NOFOLLOW LINUX_O_NOFOLLOW
#define VCH_O_CLOEXEC LINUX_O_CLOEXEC
#endif
// struct linux_stat has the stat64 layout on i386, which only __NR_fstat64 fills
#if defined(__NR_fstat64)
#define VCH_NR_FSTAT __NR_fstat64
#else
#define VCH_NR_FSTAT __NR_fstat
#endif
#define VCH_RESOLVE_NO_MAGICLINKS 0x02
#define VCH_RESOLVE_NO_SYMLINKS 0x04
#define VCH_RESOLVE_IN_ROOT 0x10
#define VCH_FALLBACK (-100000)
#define VCH_F_DUPFD_CLOEXEC 1030
#define VCH_HIGH_FD 1000
LINUX_ABI_BEGIN
struct vch_open_how { unsigned long long flags, mode, resolve; };
LINUX_ABI_END
static int vch_fast_off;
static int vch_prefix_fd = -1;
static unsigned long long vch_prefix_dev, vch_prefix_ino;

static int vch_prefix_fd_get(void)
{
	stat_t st;
	// the process may have closed our descriptor (closefrom) and reused its number: check it still is the prefix
	if (vch_prefix_fd >= 0 && LINUX_SYSCALL(VCH_NR_FSTAT, vch_prefix_fd, &st) == 0 &&
		st.st_dev == vch_prefix_dev && st.st_ino == vch_prefix_ino)
		return vch_prefix_fd;
	int fd = LINUX_SYSCALL(__NR_openat, LINUX_AT_FDCWD, prefix_path, VCH_O_PATH | VCH_O_DIRECTORY | VCH_O_CLOEXEC);
	if (fd < 0)
		return -1;
	if (LINUX_SYSCALL(VCH_NR_FSTAT, fd, &st) != 0)
	{
		LINUX_SYSCALL(__NR_close, fd);
		return -1;
	}
	// The descriptor stays open for the life of the process. Keep it out of the low numbers, where the guest expects
	// open() to hand out the lowest free one. A process whose descriptor limit does not reach this high gets no fast
	// path.
	int high = LINUX_SYSCALL(__NR_fcntl, fd, VCH_F_DUPFD_CLOEXEC, VCH_HIGH_FD);
	LINUX_SYSCALL(__NR_close, fd);
	if (high < 0)
	{
		vch_fast_off = 1;
		return -1;
	}
	vch_prefix_dev = st.st_dev;
	vch_prefix_ino = st.st_ino;
	vch_prefix_fd = high;
	return high;
}

// the prefix changed (or is being set): the descriptor of the old one is of no use
static void vch_prefix_fd_reset(void)
{
	if (vch_prefix_fd >= 0)
		LINUX_SYSCALL(__NR_close, vch_prefix_fd);
	vch_prefix_fd = -1;
}

// is `p` (at a component start, after a '/') "Volumes/SystemRoot" followed by '/' or the end
static bool vch_is_exit_component(const char* p)
{
	return strncasecmp_l(p, EXIT_PATH + 1, sizeof(EXIT_PATH) - 2, LC_C_LOCALE) == 0 &&
		(p[sizeof(EXIT_PATH) - 2] == '/' || p[sizeof(EXIT_PATH) - 2] == '\0');
}

// paths the fast path leaves to the walk: "..", a /Volumes/SystemRoot anywhere, a leading /proc (in the prefix)
static bool vch_plain(const char* path, bool in_prefix)
{
	if (in_prefix && strncmp(path, "/proc", 5) == 0 && (path[5] == '/' || path[5] == '\0'))
		return false;
	for (const char* p = path; *p; p++)
	{
		if (*p != '/')
			continue;
		if (p[1] == '.' && p[2] == '.' && (p[3] == '/' || p[3] == '\0'))
			return false;
		if (vch_is_exit_component(p + 1))
			return false;
	}
	return true;
}

// resolve `path` (absolute, in the prefix or in the real root): the Linux path in `out` and its length,
// -LINUX_ENOENT, or VCH_FALLBACK (or another negative error) for "use the walk"
static int vch_resolve(const char* path, bool in_prefix, bool follow, char* out, int outsize)
{
	struct vch_open_how how = {
		.flags = VCH_O_PATH | VCH_O_CLOEXEC | (follow ? 0 : VCH_O_NOFOLLOW),
		.mode = 0,
		.resolve = VCH_RESOLVE_NO_MAGICLINKS | (in_prefix ? VCH_RESOLVE_IN_ROOT : VCH_RESOLVE_NO_SYMLINKS),
	};
	int dfd = LINUX_AT_FDCWD;
	if (in_prefix)
	{
		dfd = vch_prefix_fd_get();
		if (dfd < 0)
			return VCH_FALLBACK;
	}
	int fd = LINUX_SYSCALL(__NR_openat2, dfd, path, &how, sizeof(how));
	if (fd < 0)
	{
		if (fd == -38 /* ENOSYS */ || fd == -22 /* EINVAL: unknown openat2 flags */)
			vch_fast_off = 1;
		return fd;
	}
	// To the kernel an XSym link (FAT, exFAT) is a regular file, so a final one is not followed: leave it to the walk
	stat_t last;
	// Stat what was opened; Example (#bybylang): if follow and fstat(fd).looks_like_xsym: fallback()
	if (follow && LINUX_SYSCALL(VCH_NR_FSTAT, fd, &last) == 0 && maybe_xsym_link(&last))
	{
		// The walk looks the path up itself; Example (#bybylang): close(fd)
		LINUX_SYSCALL(__NR_close, fd);
		return VCH_FALLBACK;
	}
	char buf[50];
	__simple_sprintf(buf, "/proc/self/fd/%d", fd);
#if defined(__NR_readlink)
	int rv = LINUX_SYSCALL(__NR_readlink, buf, out, outsize - 1);
#else
	int rv = LINUX_SYSCALL(__NR_readlinkat, LINUX_AT_FDCWD, buf, out, outsize - 1);
#endif
	if (rv > 0 && rv < outsize - 1)
	{
		out[rv] = '\0';
		// The file can be unlinked or replaced (rename) since the open: Linux then appends " (deleted)", which
		// must not be taken for a name. The walk looks the path up again.
		if (rv > 10 && memcmp(out + rv - 10, " (deleted)", 10) == 0)
		{
			stat_t fst, nst;
			if (LINUX_SYSCALL(VCH_NR_FSTAT, fd, &fst) != 0 || vch_lstat(out, &nst) != 0 ||
				nst.st_dev != fst.st_dev || nst.st_ino != fst.st_ino)
				rv = 0;
		}
	}
	LINUX_SYSCALL(__NR_close, fd);
	if (rv <= 0 || rv >= outsize - 1)
		return VCH_FALLBACK;
	if (in_prefix)
	{
		// must be the prefix or below it, and not inside its /proc or /Volumes/SystemRoot mounts
		if (rv < prefix_path_len || strncmp(out, prefix_path, prefix_path_len) != 0 ||
			(out[prefix_path_len] != '/' && out[prefix_path_len] != '\0'))
			return VCH_FALLBACK;
		const char* rest = out + prefix_path_len;
		if ((strncmp(rest, "/proc", 5) == 0 && (rest[5] == '/' || rest[5] == '\0')) ||
			(rest[0] == '/' && vch_is_exit_component(rest + 1)))
			return VCH_FALLBACK;
	}
	return rv;
}

// true if it produced the result (ctxt->current_path, *out_rv); false: *out_rv is -LINUX_ENOENT if the kernel found a
// component missing, and the walk has to run as before
static bool vchroot_fast(struct context* ctxt, const char* input_path, int* out_rv)
{
	char path[4096];
	bool in_prefix;
	int n;

	*out_rv = VCH_FALLBACK;
	if (vch_fast_off)
		return false;

	if (*input_path == '/')
	{
		if (ctxt->current_root_len == 0)
			return false;
		if (vch_is_exit_component(input_path + 1))
		{
			const char* rest = input_path + sizeof(EXIT_PATH) - 1;
			if (*rest != '/')
				return false;
			in_prefix = false;
			n = strlen(rest);
			if (n + 1 > (int)sizeof(path))
				return false;
			memcpy(path, rest, n + 1);
		}
		else
		{
			in_prefix = true;
			n = strlen(input_path);
			if (n + 1 > (int)sizeof(path))
				return false;
			memcpy(path, input_path, n + 1);
		}
	}
	else
	{
		// relative to a directory (ctxt->current_path, a Linux path): in the prefix or in the real root
		in_prefix = ctxt->current_root_len > 0;
		const char* dir = ctxt->current_path + ctxt->current_root_len;
		int dl = ctxt->current_path_len - ctxt->current_root_len;
		int il = strlen(input_path);
		if (dl + il + 2 > (int)sizeof(path))
			return false;
		memcpy(path, dir, dl);
		path[dl] = '/';
		memcpy(path + dl + 1, input_path, il + 1);
		n = dl + 1 + il;
	}

	if (!vch_plain(path, in_prefix))
		return false;

	// Resolve back into `path`: for a relative input, current_path is where the walk starts, so it must stay as it is
	// unless the fast path succeeds.
	int rv = vch_resolve(path, in_prefix, ctxt->follow, path, sizeof(path));
	if (rv >= 0)
	{
		memcpy(ctxt->current_path, path, rv + 1);
		if (rv == 1 && ctxt->current_path[0] == '/')
		{
			rv = 0;
			ctxt->current_path[0] = '\0';
		}
		ctxt->current_path_len = rv;
		*out_rv = 0;
		return true;
	}
	// anything but a plain success (a missing component, a dangling link, ENOTDIR, ELOOP, a case-insensitive match,
	// permission errors) is not worked out here
	*out_rv = rv;
	return false;
}

// Programs ask for files that do not exist about as often as for those that do (a bundle's resources in every
// language, the places a library may be in). For such an absolute path, which vchroot_fast() has found to have a missing
// component, the kernel resolves the part that exists, and only that directory is searched for another spelling of the
// missing name. The rest is appended as it is, as in the walk. false: run the walk.
// Not a part of vchroot_fast(), whose buffer would sit under those of the directory scan.
__attribute__((noinline))
static bool vchroot_fast_missing(struct context* ctxt, const char* input_path)
{
	char* const out = ctxt->current_path;
	const int size = sizeof(ctxt->current_path);
	const bool in_prefix = !vch_is_exit_component(input_path + 1);
	if (!in_prefix)
		input_path += sizeof(EXIT_PATH) - 1;

	// Leave out components until the rest exists. Usually the first one does it, and the walk is no slower than a long
	// row of attempts.
	int end = strlen(input_path);
	int len = -LINUX_ENOENT;
	for (int tries = 0; tries < 4 && len == -LINUX_ENOENT; tries++)
	{
		while (end > 0 && input_path[end - 1] == '/')
			end--;
		while (end > 0 && input_path[end - 1] != '/')
			end--;
		if (end == 0)
			return false;
		memcpy(out, input_path, end);
		out[end] = '\0';
		len = vch_resolve(out, in_prefix, true, out, size);
	}
	if (len < 0)
		return false;
	if (len == 1 && out[0] == '/')
		len = 0;

	const char* comp = input_path + end;
	const int comp_len = strcspn(comp, "/");
	if (comp_len == 0 || comp_len > 255 || (comp_len == 1 && comp[0] == '.') ||
		len + (int)strlen(comp) + 2 > size)
		return false;

	// the name itself: a link that leads nowhere exists
	stat_t st;
	out[len] = '/';
	memcpy(out + len + 1, comp, comp_len);
	out[len + 1 + comp_len] = '\0';
	if (vch_lstat(out, &st) != -LINUX_ENOENT)
		return false;
	if (icase_enabled)
	{
		bool found = false;
		char name[ICASE_NAME_MAX];
		uint16_t name_len;
		int scanned_len;

		out[len] = '\0';
		const char* parent = len > 0 ? out : "/";
		if (vch_lstat(parent, &st) != 0)
			return false;
		if (!icase_cache_lookup(&st, out + len + 1, &found, name, &name_len))
			found = icase_scan_dir(parent, &st, 0, out + len + 1, comp_len, name, sizeof(name), &scanned_len);
		if (found)
			return false;
		out[len] = '/';
	}

	int n = len;
	const char* next;
	for (const char* p = comp; next_component(p, &next); p = *next ? next + 1 : next)
	{
		const int l = next - p;
		if (l == 0 || (l == 1 && p[0] == '.'))
			continue;
		out[n++] = '/';
		memcpy(out + n, p, l);
		n += l;
	}
	out[n] = '\0';
	ctxt->current_path_len = n;
	ctxt->unknown_component = true;
	return true;
}


// allow_fast false runs the component walk only; *used_fast (optional) tells whether the fast path produced the result
static int vchroot_expand_ex(struct vchroot_expand_args* args, bool allow_fast, bool* used_fast)
{
	struct context ctxt;

#ifndef TEST
	if (prefix_path_len == -1)
		init_vchroot_path();
#endif

	ctxt.unknown_component = false;
	ctxt.symlinks_followed = 0;
	ctxt.current_root = prefix_path;
	ctxt.current_root_len = prefix_path_len;
	ctxt.follow = !!(args->flags & VCHROOT_FOLLOW);
	ctxt.strict = args->flags & VCHROOT_STRICT;
	ctxt.depth = 0;
	ctxt.start_len = -1;

	const char* input_path = args->path;

	// "/.nofollow/<path>" is <path> resolved without following any symlink (the path-prefix form of
	// O_NOFOLLOW_ANY, Darwin 23+). Observed on macOS 26.7.3: /.nofollow/<dir>/file resolves like <dir>/file,
	// a symlink anywhere in the path (including the last component, for stat and open) fails with ELOOP, and
	// lstat of a symlink in the last component works. Taken literally the prefix named a directory that does not
	// exist, so every such path failed with ENOENT.
	// The prefix is stripped and the last component is not followed. The ELOOP refusal of symlinks is not
	// enforced (the path is accepted wherever it resolves), which is more permissive than macOS.
	if (strncmp(input_path, "/.nofollow/", 11) == 0)
	{
		input_path += 10;
		ctxt.follow = false;
	}

	if (*input_path == '\0')
		return -LINUX_ENOENT;

	if (*input_path == '/' && (ctxt.strict & VCHROOT_RESOLVE_BENEATH))
		return -LINUX_EXDEV;

	if (*input_path != '/')
	{
		char buf[50];

		if (args->dfd != -100)
			__simple_sprintf(buf, "/proc/self/fd/%d", args->dfd);
		else
			strcpy(buf, "/proc/self/cwd");

		#if defined(__NR_readlink)
			int rv = LINUX_SYSCALL(__NR_readlink, buf, ctxt.current_path, sizeof(ctxt.current_path) - 1);
		#else
			int rv = LINUX_SYSCALL(__NR_readlinkat, LINUX_AT_FDCWD, buf, ctxt.current_path, sizeof(ctxt.current_path) - 1);
		#endif

		if (rv < 0)
			return rv;
		
		// If we got "/", then turn it into "", because our algorithm will add a trailing slash later
		if (rv == 1 && ctxt.current_path[0] == '/')
		{
			ctxt.current_path[0] = '\0';
			ctxt.current_path_len = 0;
		}
		else
		{
			ctxt.current_path_len = rv;
			ctxt.current_path[rv] = '\0';
		}

		// Are we outside the vchrooted area already?
		if (ctxt.current_path_len < ctxt.current_root_len || strncmp(ctxt.current_path, ctxt.current_root, ctxt.current_root_len) != 0)
		{
			ctxt.current_root = "";
			ctxt.current_root_len = 0;
		}
		ctxt.start_len = ctxt.current_path_len;
	}

	int rv;
	// the fast path cannot tell which symlinks or ".." the kernel went through
	bool fast = allow_fast && !ctxt.strict && vchroot_fast(&ctxt, input_path, &rv);
	if (!fast && allow_fast && !ctxt.strict && rv == -LINUX_ENOENT && *input_path == '/')
	{
		fast = vchroot_fast_missing(&ctxt, input_path);
		rv = 0;
	}
	if (used_fast)
		*used_fast = fast;
	if (!fast)
		rv = vchroot_run(input_path, &ctxt);
	if (ctxt.current_path_len > 0)
		strcpy(args->path, ctxt.current_path);
	else
		strcpy(args->path, "/");
	args->start_len = ctxt.start_len;

#ifndef TEST
	// Darling's own sidecar of extended attributes is not a file of the guest (see appledouble.h)
	if (rv == 0 && appledouble_hidden(args->dfd, args->path))
		return -LINUX_ENOENT;
#endif

	return rv;
}

int vchroot_expand(struct vchroot_expand_args* args)
{
	return vchroot_expand_ex(args, true, NULL);
}

// stat(2): a final link is followed
static int vch_stat(const char* path, stat_t* st)
{
#if defined(__NR_stat64)
	return LINUX_SYSCALL(__NR_stat64, path, st);
#elif defined(__NR_stat)
	return LINUX_SYSCALL(__NR_stat, path, st);
#elif __NR_newfstatat
	return LINUX_SYSCALL(__NR_newfstatat, LINUX_AT_FDCWD, path, st, 0);
#else
	return LINUX_SYSCALL(__NR_fstatat64, LINUX_AT_FDCWD, path, st, 0);
#endif
}

// whether the two paths lead to one file; not if either cannot be inspected
static bool vch_same_file(const char* a, const char* b)
{
	stat_t sa, sb;
	return vch_stat(a, &sa) == 0 && vch_stat(b, &sb) == 0 && sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

static int vchroot_run(const char* input_path, struct context* ctxt)
{
	if (*input_path == '/')
	{
		strcpy(ctxt->current_path, ctxt->current_root);
		ctxt->current_path_len = strlen(ctxt->current_path);
		input_path++;
	}

	const char* end;
	while (next_component(input_path, &end))
	{
		const unsigned int len = end - input_path;

		if ((len == 1 && input_path[0] == '.') || len == 0) // . or nothing (//)
		{
			// nothing to do
		}
		else
		{
			// append /
			ctxt->current_path[ctxt->current_path_len++] = '/';
			ctxt->current_path[ctxt->current_path_len] = '\0';

			if (len == 2 && input_path[0] == '.' && input_path[1] == '.') // ..
			{
				if (ctxt->strict)
				{
					// The components after a missing one are not looked at, so popping back over it would let
					// symlinks behind it through. macOS fails such a path with ENOENT anyway.
					if (ctxt->unknown_component)
						return -LINUX_ENOENT;
					if ((ctxt->strict & VCHROOT_RESOLVE_BENEATH) && ctxt->depth-- == 0)
						return -LINUX_EXDEV;
				}

				// Returning back into the vchrooted area
				if (ctxt->current_path_len <= 1)
				{
					strcpy(ctxt->current_path, prefix_path);
					strcat(ctxt->current_path, EXIT_PATH);
					ctxt->current_path_len = prefix_path_len + sizeof(EXIT_PATH);

					ctxt->current_path[ctxt->current_path_len-1] = '/';
					ctxt->current_path[ctxt->current_path_len] = '\0';

					ctxt->current_root = prefix_path;
					ctxt->current_root_len = prefix_path_len;
				}

				// current_path always ends with a slash
				// p points before the last /
				char* p = ctxt->current_path + ctxt->current_path_len - 2;

				while (true)
				{
					if (*p == '/')
					{
						*p = '\0';
						ctxt->current_path_len = p - ctxt->current_path;

						// We cannot exit current_root via ..
						if (ctxt->current_path_len < ctxt->current_root_len)
						{
							// Post-pop safety clamp: if popping a path component
							// left the path shallower than current_root, clamp back to current_root
							// rather than failing with -LINUX_ENOENT (which broke cd .. from root).
							strcpy(ctxt->current_path, ctxt->current_root);
							ctxt->current_path_len = ctxt->current_root_len;
						}
						break;
					}
					p--;
				}
			}
			else
			{
				if (len + ctxt->current_path_len + 2 > sizeof(ctxt->current_path))
					return -LINUX_ENOENT;
				
				// Append the component
				const int prevlen = ctxt->current_path_len;

				memcpy(ctxt->current_path + ctxt->current_path_len, input_path, len);
				ctxt->current_path_len += len;
				ctxt->depth++;
				ctxt->current_path[ctxt->current_path_len] = '\0';

				// Only analyze the last path component if we haven't had an unresolvent ENOENT before
				if (!ctxt->unknown_component)
				{
					stat_t st;
					int status = vch_lstat(ctxt->current_path, &st);

					if (icase_enabled && status == -LINUX_ENOENT)
					{
						// Look for a name that is the same to a case- and normalization-insensitive file system, as
						// APFS is (see name_equivalence.c)
						// Examine the directory above
						ctxt->current_path[prevlen-1] = '\0';
						const char* parent_dir = (prevlen > 1) ? ctxt->current_path : "/";
						const char* comp = ctxt->current_path + prevlen;
						const size_t comp_len = (size_t)(ctxt->current_path_len - prevlen);

						stat_t parent_st;
						#if defined(__NR_lstat64)
							int parent_status = LINUX_SYSCALL(__NR_lstat64, parent_dir, &parent_st);
						#elif defined(__NR_lstat)
							int parent_status = LINUX_SYSCALL(__NR_lstat, parent_dir, &parent_st);
						#else
							#if __NR_newfstatat
								int parent_status = LINUX_SYSCALL(__NR_newfstatat, LINUX_AT_FDCWD, parent_dir, &parent_st, LINUX_AT_SYMLINK_NOFOLLOW);
							#else
								int parent_status = LINUX_SYSCALL(__NR_fstatat64, LINUX_AT_FDCWD, parent_dir, &parent_st, LINUX_AT_SYMLINK_NOFOLLOW);
							#endif
						#endif

						if (parent_status == 0) {
							bool cached_found = false;
							char cached_name[ICASE_NAME_MAX];
							uint16_t cached_len = 0;
							if (icase_cache_lookup(&parent_st, comp, &cached_found, cached_name, &cached_len)) {
								if (cached_found) {
									if (prevlen + cached_len + 2 <= sizeof(ctxt->current_path)) {
										memcpy(ctxt->current_path + prevlen, cached_name, cached_len + 1);
										ctxt->current_path_len = prevlen + cached_len;
									} else {
										ctxt->unknown_component = true;
									}
								} else {
									ctxt->unknown_component = true;
								}
								ctxt->current_path[prevlen-1] = '/';
								goto after_icase;
							}
						}

						int matched_len = 0;
						if (icase_scan_dir(parent_dir, &parent_st, parent_status,
						                   comp, comp_len,
						                   ctxt->current_path + prevlen,
						                   sizeof(ctxt->current_path) - prevlen,
						                   &matched_len)) {
							ctxt->current_path_len = prevlen + matched_len;
						} else {
							ctxt->unknown_component = true;
						}
						// Restore the / we removed a few lines above
						ctxt->current_path[prevlen-1] = '/';
after_icase:
						// The name found may be a symbolic link: it is followed as one spelled that way, not left to
						// the kernel, which knows nothing of the guest's root.
						if (!ctxt->unknown_component)
							status = vch_lstat(ctxt->current_path, &st);
					}
					if (status == 0 && ((st.st_mode & LINUX_S_IFMT) == LINUX_S_IFLNK || maybe_xsym_link(&st)))
					{
						// Follow symlink if follow is true or if we haven't reached the end of the input path yet
						if (ctxt->follow || *end)
						{
							char link[1024];
							int rv;

							if ((st.st_mode & LINUX_S_IFMT) == LINUX_S_IFLNK)
							{
							#if defined(__NR_readlink)
								rv = LINUX_SYSCALL(__NR_readlink, ctxt->current_path, link, sizeof(link) - 1);
							#else
								rv = LINUX_SYSCALL(__NR_readlinkat, LINUX_AT_FDCWD, ctxt->current_path, link, sizeof(link) - 1);
							#endif

								if (rv < 0)
									return rv;
							}
							else
							{
								// A regular file that may be a symbolic link stored as an XSym file
								// (FAT, exFAT; see xsym.c); if it is not one, it is just a file.
								rv = read_xsym_link(ctxt->current_path, link, sizeof(link) - 1);
								if (rv < 0)
									goto ignore_symlink;
							}

							link[rv] = '\0';

							// Darling's own links stand for mounts of host directories: a strict lookup goes through them.
							const bool mount = ctxt->current_root_len > 0 &&
								vch_is_mount_link(ctxt->current_path + ctxt->current_root_len, link);
							if (!mount && (ctxt->strict & VCHROOT_NOFOLLOW_ANY))
								return -LINUX_ELOOP;
							if (!mount && link[0] == '/' && (ctxt->strict & VCHROOT_RESOLVE_BENEATH))
								return -LINUX_EXDEV;

							// https://github.com/darlinghq/darling/issues/916
							// Special procfs hack due to the presence of broken symlinks in /proc/xxx/fd/ used to
							// point to sockets, pipes or anonymous inodes.
							// Inside a prefix the path reads <prefix>/proc/..., so look past the current root.
							bool host_target = false;
							if (strncmp(ctxt->current_path + ctxt->current_root_len, "/proc/", 6) == 0)
							{
								if (link[0] != '/')
								{
									if (strchr(link, ':') != 0)
										goto ignore_symlink;
								}
								// fd, cwd and exe hold host paths. "/" (the root link) stays the guest's root.
								else if (link[1] != '\0' && !(strncmp(link, "/proc", 5) == 0 && (link[5] == '/' || link[5] == '\0')))
								{
									// go on from the host path while it names what the link does; once the file is
									// deleted or replaced, only the kernel can open it, through the link
									if (!vch_same_file(ctxt->current_path, link))
										goto ignore_symlink;
									host_target = true;
								}
							}

							// Remove the last component (because it will be substituted with symlink contents)
							if (link[0] != '/') // Only bother to do that if we know that the symlink is not absolute
							{
								ctxt->current_path_len = prevlen - 1; // kill the last slash as well
								ctxt->current_path[ctxt->current_path_len] = '\0';
							}

							// Symbolic link resolution
							const bool orig_follow = ctxt->follow;

							ctxt->follow = true;
							if (++ctxt->symlinks_followed > MAX_SYMLINKS_FOLLOWED)
								return -LINUX_ELOOP;
							ctxt->depth--; // the link's own name, replaced by its target
							const unsigned int strict = ctxt->strict;
							if (mount)
								ctxt->strict = 0; // the host's side of the mount is taken as it is

							// resolve absolute symlinks within the prefix
							//
							// however, DON'T resolve `/proc` symlinks within the prefix.
							// anything under `/proc` is from Linux's `/proc` since we bind-mount it, so we can special-case them because we want those to be Linux-root relative.
							// see https://github.com/darlinghq/darling/issues/1052 for the issue this works around.
							//
							// symlinks found after leaving the prefix through /Volumes/SystemRoot
							// (current_root is empty) are host symlinks, so they stay relative
							// to the host root (e.g. /etc/resolv.conf -> /run/...).
							const char* target = link;
							if (host_target)
							{
								// back into the prefix when the host path lies there, else into the real root
								if (strncmp(link, prefix_path, prefix_path_len) == 0 &&
									(link[prefix_path_len] == '/' || link[prefix_path_len] == '\0'))
								{
									ctxt->current_root = prefix_path;
									ctxt->current_root_len = prefix_path_len;
									target = link[prefix_path_len] ? link + prefix_path_len : "/";
								}
								else
								{
									ctxt->current_root = "";
									ctxt->current_root_len = 0;
								}
							}
							else if (link[0] == '/' && ctxt->current_root_len > 0 && !(strncmp(link, "/proc/", 6) == 0 || (rv == 5 && strncmp(link, "/proc", 5) == 0))) {
								ctxt->current_root = prefix_path;
								ctxt->current_root_len = prefix_path_len;
							}
							// ... except one whose target is itself a /Volumes/SystemRoot path: a Darwin program wrote it
							// (the host root never has a /Volumes/SystemRoot), and it names the file as that program sees
							// it. It is resolved the same way, through the prefix, which leads to the real root again;
							// taken as a host path it would not exist. Test: darling/tests/vchroot-systemroot-symlink.c
							else if (link[0] == '/' && ctxt->current_root_len == 0 &&
								strncasecmp_l(link, EXIT_PATH, sizeof(EXIT_PATH) - 1, LC_C_LOCALE) == 0 &&
								(link[sizeof(EXIT_PATH) - 1] == '/' || link[sizeof(EXIT_PATH) - 1] == '\0')) {
								ctxt->current_root = prefix_path;
								ctxt->current_root_len = prefix_path_len;
							}

							rv = vchroot_run(target, ctxt);

							ctxt->follow = orig_follow;
							if (mount)
							{
								ctxt->strict = strict;
								ctxt->depth = 0; // ".." may not leave the mount again
							}

							if (rv != 0)
								return rv;
						}
					}
				}

ignore_symlink:

				if (ctxt->current_root_len > 0 && ctxt->current_path_len - ctxt->current_root_len == sizeof(EXIT_PATH)-1)
				{
					if (strncasecmp_l(ctxt->current_path + ctxt->current_root_len, EXIT_PATH, sizeof(EXIT_PATH) - 1, LC_C_LOCALE) == 0)
					{
						// Switch to the real system root
						ctxt->current_path[0] = '\0';
						ctxt->current_path_len = 0;
						ctxt->current_root = "";
						ctxt->current_root_len = 0;
						ctxt->start_len = -1;
					}
				}
			}
		}

		// Move on to the next component
		input_path = end;
		while (*input_path == '/')
			input_path++;
	}

	return 0;
}

static bool next_component(const char* from, const char** end)
{
	const char* pos = from;
	while (*pos != '/' && *pos)
		pos++;
	*end = pos;
	return *from;
}

static bool vch_top_linked(const char* top, size_t len);

int vchroot_fdpath(struct vchroot_fdpath_args* args)
{
#ifndef TEST
	if (prefix_path_len == -1)
		init_vchroot_path();
#endif

	char buf[50];
	char link[4096];

	__simple_sprintf(buf, "/proc/self/fd/%d", args->fd);

	#if defined(__NR_readlink)
		int rv = LINUX_SYSCALL(__NR_readlink, buf, link, sizeof(link) - 1);
	#else
		int rv = LINUX_SYSCALL(__NR_readlinkat, LINUX_AT_FDCWD, buf, link, sizeof(link) - 1);
	#endif
	if (rv < 0)
		return rv;

	// readlink does not report truncation separately. Never return a partial
	// path as a valid guest path when the input buffer may have filled.
	if ((unsigned int)rv >= sizeof(link) - 1)
		return -LINUX_ENAMETOOLONG;
	link[rv] = '\0';

	// Linux appends " (deleted)" once the file is unlinked; macOS (observed on 26.1) keeps the original path. The
	// suffix is real only if that exact name exists and is this very file. See vchroot-fdpath-unlinked.md.
	if (rv > 10 && memcmp(link + rv - 10, " (deleted)", 10) == 0)
	{
		stat_t fst, nst;
		if (LINUX_SYSCALL(VCH_NR_FSTAT, args->fd, &fst) == 0 &&
			!(vch_lstat(link, &nst) == 0 && nst.st_dev == fst.st_dev && nst.st_ino == fst.st_ino))
		{
			rv -= 10;
			link[rv] = '\0';
		}
	}

	if (rv >= prefix_path_len && strncmp(link, prefix_path, prefix_path_len) == 0 &&
		(link[prefix_path_len] == '\0' || link[prefix_path_len] == '/'))
	{
		const char* guest_path = link + prefix_path_len;
		if (*guest_path == '\0')
			guest_path = "/";
		if (args->maxlen < strlen(guest_path) + 1)
			return -LINUX_ENAMETOOLONG;
		strcpy(args->path, guest_path);
	}
	else if (link[0] == '/' && vch_top_linked(link + 1, strcspn(link + 1, "/")))
	{
		if (args->maxlen < (unsigned int) rv + 1)
			return -LINUX_ENAMETOOLONG;
		memcpy(args->path, link, rv + 1);
	}
	else
	{
		// the host's root is /Volumes/SystemRoot, without a slash at its end
		if (rv == 1)
			link[--rv] = '\0';
		if (args->maxlen < sizeof(EXIT_PATH) + rv)
			return -LINUX_ENAMETOOLONG;

		memcpy(args->path, EXIT_PATH, sizeof(EXIT_PATH) - 1);
		memcpy(args->path + sizeof(EXIT_PATH) - 1, link, rv+1);
	}

	return 0;
}

// Whether the link at `guest_path` with `target` is one Darling makes to show a host directory in the guest:
// /private/tmp (which in the Termux layout leads to the tmp of an installation prefix), or a top-level /NAME (/dev, /home, ...) leading to /Volumes/SystemRoot/NAME.
static bool vch_is_mount_link(const char* guest_path, const char* target)
{
	if (strcmp(guest_path, "/private/tmp") == 0)
	{
		// ../Volumes/SystemRoot[<prefix>]/tmp, with nothing in <prefix> that climbs back out
		static const char host[] = "../Volumes/SystemRoot/";
		if (strncmp(target, host, sizeof(host) - 1) != 0)
			return false;
		const char* rest = target + sizeof(host) - 2;
		const size_t len = strlen(rest);
		return len >= 4 && strcmp(rest + len - 4, "/tmp") == 0 && vch_plain(rest, false);
	}

	const char* name = guest_path + 1;
	if (strchr(name, '/'))
		return false;
	if (*target == '/')
		target++;
	return strncmp(target, EXIT_PATH + 1, sizeof(EXIT_PATH) - 2) == 0 && target[sizeof(EXIT_PATH) - 2] == '/' &&
		strcmp(target + sizeof(EXIT_PATH) - 1, name) == 0;
}

// whether the prefix's own /TOP (LEN bytes) is a link to /Volumes/SystemRoot/TOP, which names the host's /TOP
// (a prefix can link each top-level host dir the macOS root lacks, /home, /srv, ...): then a host path
// under it is the same path in the prefix. A program whose working directory is the host's /home/me/src sees
// /home/me/src (as the paths it was given name it), not /Volumes/SystemRoot/home/me/src, which SwiftLint's
// excluded paths (from a /home/... config path) never matched.
static bool vch_top_linked(const char* top, size_t len)
{
	char link[4096], target[sizeof(EXIT_PATH) + 257];
	if (len == 0 || len > 255 || prefix_path_len + 1 + len >= sizeof(link))
		return false;
	memcpy(link, prefix_path, prefix_path_len);
	link[prefix_path_len] = '/';
	memcpy(link + prefix_path_len + 1, top, len);
	link[prefix_path_len + 1 + len] = '\0';
#if defined(__NR_readlink)
	int n = LINUX_SYSCALL(__NR_readlink, link, target, sizeof(target));
#else
	int n = LINUX_SYSCALL(__NR_readlinkat, LINUX_AT_FDCWD, link, target, sizeof(target));
#endif
	if (n != (int) (sizeof(EXIT_PATH) + len) || target[0] != '/')
		return false;
	target[n] = '\0';
	return vch_is_mount_link(link + prefix_path_len, target);
}

int vchroot_unexpand(struct vchroot_unexpand_args* args)
{
	if (strncmp(args->path, prefix_path, prefix_path_len) == 0 &&
		(args->path[prefix_path_len] == '\0' || args->path[prefix_path_len] == '/'))
	{
		int bytes = strlen(args->path + prefix_path_len) + 1;
		memmove(args->path, args->path + prefix_path_len, bytes);

		if (args->path[0] == '\0')
			strcpy(args->path, "/");
	}
	else if (args->path[0] == '/' && vch_top_linked(args->path + 1, strcspn(args->path + 1, "/")))
		;
	else
	{
		// as in vchroot_fdpath
		if (strcmp(args->path, "/") == 0)
			args->path[0] = '\0';
		int bytes = strlen(args->path) + 1;
		memmove(args->path + sizeof(EXIT_PATH) - 1, args->path, bytes);
		memcpy(args->path, EXIT_PATH, sizeof(EXIT_PATH) - 1);
	}

	return 0;
}

#ifdef TEST
int main(int argc, const char** argv)
{
	if (argc != 3)
	{
		printf("Usage: vchroot_expand <vchroot_dir> <path_to_expand>\n");
		return 1;
	}

	int dfd = open(argv[1], O_RDONLY | O_DIRECTORY);
	__darling_vchroot(dfd);
	close(dfd);

	if (getenv("ICASE"))
		icase_enabled = true;

	struct vchroot_expand_args args;
	args.dfd = -100;
	strcpy(args.path, argv[2]);

	int rv = vchroot_expand(&args);
	printf("vchroot_expand() rv = %d\n", rv);
	printf("-> path = %s\n", args.path);

	if (rv == 0)
	{
		int fd = open(args.path, O_RDONLY);
		struct vchroot_fdpath_args fdpath_args;
		char buf[4096];

		fdpath_args.path = buf;
		fdpath_args.maxlen = sizeof(buf);
		fdpath_args.fd = fd;

		rv = vchroot_fdpath(&fdpath_args);

		printf("vchroot_fdpath() rv = %d\n", rv);
		if (rv >= 0)
			printf("-> path = %s\n", buf);

		close(fd);
	}
	
	return 0;
}
#endif
