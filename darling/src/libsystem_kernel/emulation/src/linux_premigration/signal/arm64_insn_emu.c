/*
This file is part of Darling.

Copyright (C) 2026 Lubos Dolezel

Darling is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Darling is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Darling.  If not, see <http://www.gnu.org/licenses/>.
*/

// The core of the arm64 instruction emulation (see arm64_insn_emu.h): it decides how a faulting instruction is
// handled, writes code, manages stub memory and keeps threads from patching one site twice. The instructions
// themselves are described in arm64_insn_table.c.
//
// All of it runs in the SIGILL handler: only raw Linux syscalls, no allocation but mmap, no locks but the one
// spinlock below (all other signals are blocked while the handler runs).

#include <darling/emulation/linux_premigration/signal/arm64_insn_emu.h>

#include <stddef.h>

#if !defined(__aarch64__) && !defined(__arm64__)

void arm64_insn_emu_init(const char* envp[])
{
	(void) envp;
}

#else

#include <darling/emulation/common/base.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/conversion/mman/duct_mman.h>
#include <mach/vm_page_size.h>

enum
{
	INSN_EMU_ON = 0,
	INSN_EMU_OFF,
	INSN_EMU_TRAP,
};

static int insn_emu_mode;

static bool env_is(const char* entry, const char* setting)
{
	size_t k = 0;
	while (setting[k] != '\0' && entry[k] == setting[k])
		k++;
	return setting[k] == '\0' && entry[k] == '\0';
}

// DARLING_ARM64_INSN_EMU=0 turns the emulation off; DARLING_ARM64_INSN_EMU=trap emulates without patching code.
void arm64_insn_emu_init(const char* envp[])
{
	for (size_t i = 0; envp != NULL && envp[i] != NULL; i++)
	{
		if (env_is(envp[i], "DARLING_ARM64_INSN_EMU=0"))
			insn_emu_mode = INSN_EMU_OFF;
		else if (env_is(envp[i], "DARLING_ARM64_INSN_EMU=trap"))
			insn_emu_mode = INSN_EMU_TRAP;
	}
}

// Linux returns -errno from a failed syscall
#define SYSCALL_FAILED(r) ((unsigned long) (r) > -4096ul)

// ---- building sequences ------------------------------------------------------------------------------------------

// Darwin's arm64 ABI lets a function use 128 bytes below SP without moving SP; a sequence must not touch them.
#define RED_ZONE 128

void arm64_insn_emit(struct arm64_insn_seq* seq, uint32_t insn)
{
	if (seq->count >= ARM64_INSN_EMU_MAX_SEQ)
	{
		seq->overflow = true;
		return;
	}
	seq->insn[seq->count++] = insn;
}

unsigned arm64_insn_scratch(uint32_t avoid)
{
	for (unsigned r = 17; r >= 9; r--)
	{
		if (!(avoid & (1u << r)))
			return r;
	}
	// not reached when avoid leaves one of x9-x17 free (the header's precondition)
	return 9;
}

unsigned arm64_insn_scratch_v(uint32_t avoid)
{
	for (unsigned r = 31; r > 0; r--)
	{
		if (!(avoid & (1u << r)))
			return r;
	}
	return 0;
}

// The save area: the Q registers first (16 bytes each), then the X registers, then NZCV (8 bytes each).
static unsigned save_area(uint32_t mask, uint32_t vmask, bool nzcv)
{
	unsigned bytes = 16 * __builtin_popcount(vmask) + 8 * (__builtin_popcount(mask) + (nzcv ? 1 : 0));
	return (bytes + 15) & ~15u;
}

void arm64_insn_save(struct arm64_insn_seq* seq, uint32_t mask, bool nzcv)
{
	arm64_insn_save_v(seq, mask, 0, nzcv);
}

void arm64_insn_save_v(struct arm64_insn_seq* seq, uint32_t mask, uint32_t vmask, bool nzcv)
{
	unsigned offset = 0;
	unsigned first = 32;

	// x31 is no register to save here (it would be the zero register in STR)
	if (seq->frame != 0 || (nzcv && mask == 0) || (mask & (1u << 31)))
	{
		seq->overflow = true;
		return;
	}

	// a signal delivered while the sequence runs puts its frame below the new SP, so the saved registers are safe
	seq->frame = RED_ZONE + save_area(mask, vmask, nzcv);
	arm64_insn_emit(seq, arm64_enc_sub_imm(ARM64_REG_SP_OR_ZR, ARM64_REG_SP_OR_ZR, seq->frame));

	for (unsigned r = 0; r < 32; r++)
	{
		if (!(vmask & (1u << r)))
			continue;
		arm64_insn_emit(seq, arm64_enc_str_q(r, ARM64_REG_SP_OR_ZR, offset));
		offset += 16;
	}

	for (unsigned r = 0; r < 31; r++)
	{
		if (!(mask & (1u << r)))
			continue;
		if (first == 32)
			first = r;
		arm64_insn_emit(seq, arm64_enc_str_x(r, ARM64_REG_SP_OR_ZR, offset));
		offset += 8;
	}

	if (nzcv)
	{
		arm64_insn_emit(seq, arm64_enc_mrs_nzcv(first));
		arm64_insn_emit(seq, arm64_enc_str_x(first, ARM64_REG_SP_OR_ZR, offset));
	}

	seq->saved = mask;
	seq->saved_v = vmask;
	seq->saved_nzcv = nzcv;
}

void arm64_insn_restore(struct arm64_insn_seq* seq)
{
	unsigned offset = 16 * __builtin_popcount(seq->saved_v);
	uint32_t mask = seq->saved;

	if (seq->frame == 0)
		return;

	if (seq->saved_nzcv)
	{
		unsigned first;
		for (first = 0; !(mask & (1u << first)); first++)
			;
		arm64_insn_emit(seq, arm64_enc_ldr_x(first, ARM64_REG_SP_OR_ZR, offset + 8 * __builtin_popcount(mask)));
		arm64_insn_emit(seq, arm64_enc_msr_nzcv(first));
	}

	for (unsigned r = 0; r < 31; r++)
	{
		if (!(mask & (1u << r)))
			continue;
		arm64_insn_emit(seq, arm64_enc_ldr_x(r, ARM64_REG_SP_OR_ZR, offset));
		offset += 8;
	}

	offset = 0;
	for (unsigned r = 0; r < 32; r++)
	{
		if (!(seq->saved_v & (1u << r)))
			continue;
		arm64_insn_emit(seq, arm64_enc_ldr_q(r, ARM64_REG_SP_OR_ZR, offset));
		offset += 16;
	}

	arm64_insn_emit(seq, arm64_enc_add_imm(ARM64_REG_SP_OR_ZR, ARM64_REG_SP_OR_ZR, seq->frame));
	seq->frame = 0;
	seq->saved = 0;
	seq->saved_v = 0;
	seq->saved_nzcv = false;
}

void arm64_insn_emit_address(struct arm64_insn_seq* seq, unsigned rd, unsigned rn, int64_t offset)
{
	if (rn == ARM64_REG_SP_OR_ZR)
		offset += seq->frame;

	if (offset <= -4096 || offset >= 4096)
	{
		seq->overflow = true;
		return;
	}

	if (offset >= 0)
		arm64_insn_emit(seq, arm64_enc_add_imm(rd, rn, (uint32_t) offset));
	else
		arm64_insn_emit(seq, arm64_enc_sub_imm(rd, rn, (uint32_t) -offset));
}

// ---- the lock --------------------------------------------------------------------------------------------------

// Held while a site is looked up and patched, so that two threads never patch one site (or build two stubs for
// it), and stub memory and the site registry are changed by one thread at a time. Patching is rare (once per
// site), so a spinlock that yields is enough. The holder runs in a signal handler with all other signals blocked,
// and never faults with SIGILL itself (Darling is built for the Armv8.0 baseline), so it cannot be re-entered.
//
// The word holds the Linux process ID of the holder: a child forked while another thread held it finds a foreign
// ID there and takes the lock over, since that thread does not exist in the child.
static int insn_emu_lock_word;

static void insn_emu_lock(void)
{
	int self = (int) LINUX_SYSCALL0(__NR_getpid);

	for (;;)
	{
		int seen = 0;
		if (__atomic_compare_exchange_n(&insn_emu_lock_word, &seen, self, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
			return;
		if (seen != self
				&& __atomic_compare_exchange_n(&insn_emu_lock_word, &seen, self, false,
					__ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
			return;
		LINUX_SYSCALL0(__NR_sched_yield);
	}
}

static void insn_emu_unlock(void)
{
	__atomic_store_n(&insn_emu_lock_word, 0, __ATOMIC_RELEASE);
}

// ---- patched sites ---------------------------------------------------------------------------------------------

// Every site patched, with the word written there. A thread that faulted on a site just before another thread
// patched it finds a word that is no table instruction when it looks; if that word is the one recorded for the
// site, the thread runs it again. A word written by this file is always one the host executes (a base Armv8.0
// instruction, or a B), so this cannot loop. Any other word is not ours: the code changed, and the fault takes the
// usual path.
//
// Open-addressed hash tables allocated as needed, each at most three quarters full.
struct patched_site
{
	uint64_t pc;
	uint32_t word;
	uint32_t unused;
};

#define SITE_TABLE_BYTES 0x10000
#define SITE_TABLE_ENTRIES (SITE_TABLE_BYTES / sizeof(struct patched_site))
#define SITE_TABLE_LIMIT (SITE_TABLE_ENTRIES / 4 * 3)
#define SITE_TABLES 256

static struct patched_site* site_tables[SITE_TABLES];
static unsigned site_table_count;
static unsigned site_last_table_used;

static size_t site_hash(uint64_t pc)
{
	return (size_t) ((pc >> 2) * 0x9e3779b97f4a7c15ull >> 32) % SITE_TABLE_ENTRIES;
}

static struct patched_site* site_find(uint64_t pc)
{
	for (unsigned t = 0; t < site_table_count; t++)
	{
		struct patched_site* table = site_tables[t];
		for (size_t i = site_hash(pc); table[i].pc != 0; i = (i + 1) % SITE_TABLE_ENTRIES)
		{
			if (table[i].pc == pc)
				return &table[i];
		}
	}
	return NULL;
}

// Room for a site in the registry: its entry if it has one, else a new one (pc filled in, word 0). NULL when no
// memory is left; the site is not patched then.
static struct patched_site* site_reserve(uint64_t pc)
{
	struct patched_site* entry = site_find(pc);
	if (entry != NULL)
		return entry;

	if (site_table_count == 0 || site_last_table_used >= SITE_TABLE_LIMIT)
	{
		if (site_table_count == SITE_TABLES)
			return NULL;
		long table = LINUX_SYSCALL(__NR_mmap, NULL, SITE_TABLE_BYTES, LINUX_PROT_READ | LINUX_PROT_WRITE,
				LINUX_MAP_PRIVATE | LINUX_MAP_ANONYMOUS, -1, 0);
		if (SYSCALL_FAILED(table))
			return NULL;
		site_tables[site_table_count++] = (struct patched_site*) table;
		site_last_table_used = 0;
	}

	struct patched_site* table = site_tables[site_table_count - 1];
	size_t i = site_hash(pc);
	while (table[i].pc != 0)
		i = (i + 1) % SITE_TABLE_ENTRIES;
	table[i].pc = pc;
	table[i].word = 0;
	site_last_table_used++;
	return &table[i];
}

// ---- writing code ----------------------------------------------------------------------------------------------

// Makes the instructions written at [start, start + length) visible to instruction fetch on all cores, with the
// cache line sizes CTR_EL0 gives (Linux lets EL0 read it, and use DC CVAU and IC IVAU).
static void sync_instructions(uintptr_t start, size_t length)
{
	uint64_t ctr;
	uintptr_t end = start + length;

	__asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
	uintptr_t dline = 4u << ((ctr >> 16) & 0xf);
	uintptr_t iline = 4u << (ctr & 0xf);

	for (uintptr_t a = start & ~(dline - 1); a < end; a += dline)
		__asm__ volatile("dc cvau, %0" : : "r"(a) : "memory");
	__asm__ volatile("dsb ish" : : : "memory");
	for (uintptr_t a = start & ~(iline - 1); a < end; a += iline)
		__asm__ volatile("ic ivau, %0" : : "r"(a) : "memory");
	__asm__ volatile("dsb ish\n\tisb" : : : "memory");
}

// The protection of the mapping that holds all of [addr, addr + length), from /proc/self/maps.
static bool mapping_protection(uintptr_t addr, size_t length, int* prot)
{
	char buffer[512];
	int fd = (int) LINUX_SYSCALL(__NR_openat, LINUX_AT_FDCWD, "/proc/self/maps", LINUX_O_RDONLY | LINUX_O_CLOEXEC, 0);
	if (SYSCALL_FAILED(fd))
		return false;

	// each line: start-end perms ...
	enum { START, END, PERMS, REST } field = START;
	uintptr_t start = 0, end = 0;
	unsigned perm_index = 0;
	int perms = 0;
	bool found = false;
	long got;

	while (!found && (got = LINUX_SYSCALL(__NR_read, fd, buffer, sizeof(buffer))) > 0)
	{
		for (long i = 0; i < got && !found; i++)
		{
			char c = buffer[i];

			if (c == '\n')
			{
				field = START;
				start = end = 0;
				perm_index = 0;
				perms = 0;
				continue;
			}

			switch (field)
			{
				case START:
				case END:
				{
					int digit;
					if (c >= '0' && c <= '9')
						digit = c - '0';
					else if (c >= 'a' && c <= 'f')
						digit = c - 'a' + 10;
					else
					{
						field = (field == START) ? END : PERMS;
						break;
					}
					if (field == START)
						start = start * 16 + digit;
					else
						end = end * 16 + digit;
					break;
				}
				case PERMS:
					if (c == 'r')
						perms |= LINUX_PROT_READ;
					else if (c == 'w')
						perms |= LINUX_PROT_WRITE;
					else if (c == 'x')
						perms |= LINUX_PROT_EXEC;
					if (++perm_index == 4)
					{
						field = REST;
						if (addr >= start && addr < end)
						{
							found = true;
							if (addr + length > end)
								perms = -1;
						}
					}
					break;
				case REST:
					break;
			}
		}
	}

	LINUX_SYSCALL(__NR_close, fd);

	if (!found || perms < 0)
		return false;
	*prot = perms;
	return true;
}

// Writes count instruction words at addr. Through /proc/self/mem where possible: it writes to a private mapping
// that is not writable without changing its protection, so other threads that run code in the same page never
// fault. Otherwise the page is made RWX (never RW-only, for those threads) for the write, then put back. One aligned
// 32-bit word is written in one access either way.
static bool write_code(uintptr_t addr, const uint32_t* words, size_t count)
{
	size_t length = count * sizeof(uint32_t);

	int fd = (int) LINUX_SYSCALL(__NR_openat, LINUX_AT_FDCWD, "/proc/self/mem", LINUX_O_RDWR | LINUX_O_CLOEXEC, 0);
	if (!SYSCALL_FAILED(fd))
	{
		long written = LINUX_SYSCALL(__NR_pwrite64, fd, words, length, addr);
		LINUX_SYSCALL(__NR_close, fd);
		if (written == (long) length)
		{
			sync_instructions(addr, length);
			return true;
		}
	}

	int prot;
	if (!mapping_protection(addr, length, &prot))
		return false;

	uintptr_t page_mask = vm_page_size - 1;
	uintptr_t first = addr & ~page_mask;
	size_t span = ((addr + length + page_mask) & ~page_mask) - first;
	int rwx = LINUX_PROT_READ | LINUX_PROT_WRITE | LINUX_PROT_EXEC;

	if (SYSCALL_FAILED(LINUX_SYSCALL(__NR_mprotect, first, span, prot | rwx)))
		return false;

	volatile uint32_t* target = (volatile uint32_t*) addr;
	for (size_t i = 0; i < count; i++)
		__atomic_store_n(&target[i], words[i], __ATOMIC_RELAXED);

	LINUX_SYSCALL(__NR_mprotect, first, span, prot);
	sync_instructions(addr, length);
	return true;
}

// ---- stubs -----------------------------------------------------------------------------------------------------

// Stubs are placed in arenas mapped close to the code they serve, so that a B reaches them and they reach back.
// Arenas are mapped read-execute and written with write_code() like any other code.
#define ARENA_SIZE 0x10000
#define ARENAS 256
#define STUB_ALIGN 16

static struct
{
	uintptr_t base;
	uint32_t used;
} arenas[ARENAS];
static unsigned arena_count;

// B reaches -128 MiB to 128 MiB - 4 from itself.
static bool branch_reaches(uintptr_t from, uintptr_t to)
{
	int64_t distance = (int64_t) (to - from);
	return distance >= -(1ll << 27) && distance < (1ll << 27) && (distance & 3) == 0;
}

static bool stub_fits(uintptr_t site, uintptr_t stub, size_t length)
{
	return branch_reaches(site, stub) && branch_reaches(stub + length - 4, site + 4);
}

static uintptr_t map_arena_near(uintptr_t site)
{
	// nearest first, so that the arena serves as much of the code around the site as possible
	static const uint32_t distances_mib[] = { 1, 2, 4, 8, 16, 32, 64, 96, 120 };

	if (arena_count == ARENAS)
		return 0;

	for (unsigned d = 0; d < sizeof(distances_mib) / sizeof(distances_mib[0]); d++)
	{
		for (int direction = 1; direction >= -1; direction -= 2)
		{
			uintptr_t distance = (uintptr_t) distances_mib[d] << 20;
			uintptr_t hint;

			if (direction > 0)
				hint = site + distance;
			else if (site > distance)
				hint = site - distance;
			else
				continue;
			hint &= ~(uintptr_t) (ARENA_SIZE - 1);

			// MAP_FIXED_NOREPLACE fails where anything is mapped; a kernel older than Linux 4.17 takes the address
			// as a hint only, hence the check of where the arena landed
			long arena = LINUX_SYSCALL(__NR_mmap, hint, ARENA_SIZE, LINUX_PROT_READ | LINUX_PROT_EXEC,
					LINUX_MAP_PRIVATE | LINUX_MAP_ANONYMOUS | LINUX_MAP_FIXED_NOREPLACE, -1, 0);
			if (SYSCALL_FAILED(arena))
				continue;
			if (!stub_fits(site, (uintptr_t) arena, ARENA_SIZE))
			{
				LINUX_SYSCALL(__NR_munmap, arena, ARENA_SIZE);
				continue;
			}

			arenas[arena_count].base = (uintptr_t) arena;
			arenas[arena_count].used = 0;
			arena_count++;
			return (uintptr_t) arena;
		}
	}

	return 0;
}

// Room for a stub of length bytes within reach of site, or 0 if there is none.
static uintptr_t stub_alloc(uintptr_t site, size_t length)
{
	size_t rounded = (length + STUB_ALIGN - 1) & ~(size_t) (STUB_ALIGN - 1);

	for (int pass = 0; pass < 2; pass++)
	{
		for (unsigned a = 0; a < arena_count; a++)
		{
			uintptr_t stub = arenas[a].base + arenas[a].used;
			if (arenas[a].used + rounded <= ARENA_SIZE && stub_fits(site, stub, length))
			{
				arenas[a].used += rounded;
				return stub;
			}
		}

		if (pass == 0 && map_arena_near(site) == 0)
			break;
	}

	return 0;
}

// ---- the handler -----------------------------------------------------------------------------------------------

static const struct arm64_insn_entry* table_lookup(uint32_t insn)
{
	for (unsigned g = 0; g < arm64_insn_group_count; g++)
	{
		const struct arm64_insn_entry* entries = arm64_insn_groups[g].entries;
		unsigned count = *arm64_insn_groups[g].count;
		for (unsigned i = 0; i < count; i++)
		{
			if ((insn & entries[i].mask) == entries[i].match)
				return &entries[i];
		}
	}
	return NULL;
}

// Patches the site with the entry's replacement for insn: in place when it is one instruction, otherwise through
// a stub. Called with the lock held.
static bool patch_site(uintptr_t site, uint32_t insn, const struct arm64_insn_entry* entry)
{
	struct arm64_insn_seq seq = { .count = 0 };

	if (entry->replace == NULL || !entry->replace(insn, &seq) || seq.overflow || seq.frame != 0 || seq.count == 0)
		return false;

	struct patched_site* record = site_reserve(site);
	if (record == NULL)
		return false;

	uint32_t word;

	if (seq.count == 1)
	{
		word = seq.insn[0];
	}
	else
	{
		size_t length = (seq.count + 1) * sizeof(uint32_t);
		uintptr_t stub = stub_alloc(site, length);
		if (stub == 0)
			return false;

		uintptr_t back = stub + seq.count * sizeof(uint32_t);
		seq.insn[seq.count] = arm64_enc_b((int32_t) ((int64_t) (site + 4 - back) / 4));

		// the stub is complete and visible before any thread can branch to it
		if (!write_code(stub, seq.insn, seq.count + 1))
			return false;
		word = arm64_enc_b((int32_t) ((int64_t) (stub - site) / 4));
	}

	if (!write_code(site, &word, 1))
		return false;

	record->word = word;
	return true;
}

// Linux puts records in the signal frame's __reserved area, each with a magic and a size; a zero magic ends them.
#define FPSIMD_MAGIC 0x46508001u
#define EXTRA_MAGIC 0x45585401u

struct linux_fpsimd_context* arm64_insn_emu_fpsimd(struct linux_mcontext* mcontext)
{
	unsigned char* reserved = mcontext->__reserved;
	size_t offset = 0;

	while (offset + sizeof(struct linux_aarch64_ctx) <= sizeof(mcontext->__reserved))
	{
		struct linux_aarch64_ctx* head = (struct linux_aarch64_ctx*) (reserved + offset);
		if (head->magic == 0 || head->size < sizeof(*head) || (head->size & 15) != 0)
			break;
		if (head->magic == FPSIMD_MAGIC && head->size >= sizeof(struct linux_fpsimd_context))
			return (struct linux_fpsimd_context*) head;
		offset += head->size;
	}
	return NULL;
}

bool arm64_insn_emu_sigill(struct linux_gregset* regs, struct linux_fpsimd_context* fpsimd)
{
	struct arm64_insn_state state = { .regs = regs, .fpsimd = fpsimd };

	if (insn_emu_mode == INSN_EMU_OFF)
		return false;

	uintptr_t site = (uintptr_t) regs->pc;
	const volatile uint32_t* code = (const volatile uint32_t*) site;
	const struct arm64_insn_entry* entry;
	uint32_t insn;

	// no lock for emulation: it changes nothing shared
	if (insn_emu_mode == INSN_EMU_TRAP)
	{
		insn = *code;
		entry = table_lookup(insn);
		return entry != NULL && entry->emulate != NULL && entry->emulate(insn, &state);
	}

	// an entry that is never patched (no replacement) needs no lock either: its site cannot change underneath, and
	// taking the lock would serialize every thread that runs such instructions on one spinlock
	insn = *code;
	entry = table_lookup(insn);
	if (entry != NULL && entry->replace == NULL)
		return entry->emulate != NULL && entry->emulate(insn, &state);

	insn_emu_lock();

	// read under the lock: another thread may have patched the site since this one faulted on it
	insn = *code;
	entry = table_lookup(insn);

	if (entry == NULL)
	{
		struct patched_site* record = site_find(site);
		bool retry = record != NULL && record->word != 0 && record->word == insn;
		insn_emu_unlock();
		return retry;
	}

	bool patched = patch_site(site, insn, entry);
	insn_emu_unlock();

	if (patched)
		return true;

	return entry->emulate != NULL && entry->emulate(insn, &state);
}

#endif // arm64
