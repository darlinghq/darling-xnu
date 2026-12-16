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

#ifndef _DARLING_ARM64_INSN_EMU_H_
#define _DARLING_ARM64_INSN_EMU_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Reads DARLING_ARM64_INSN_EMU from the environment (arm64_insn_emu.c). Called once, at libsystem_kernel's
// initialization, on every architecture; it does nothing but on arm64.
void arm64_insn_emu_init(const char* envp[]);

#if defined(__aarch64__) || defined(__arm64__)

#include <darling/emulation/conversion/signal/sigaction.h>

// Native arm64: instructions of later Arm architecture extensions that the host CPU lacks.
//
// Code built for Apple silicon assumes a newer baseline than many Linux arm64 hosts have (an Armv8.0 core has no
// FEAT_LRCPC, FEAT_LRCPC2 or FEAT_LSE, for example). When such an instruction raises SIGILL, the signal handler
// looks it up in a table (arm64_insn_table.c) and, if it knows it, makes the program continue as if the CPU had
// executed it:
//
// - If the entry's replacement is a single instruction, that instruction is written over the faulting one and the
//   thread runs it again.
// - If it is longer, the sequence goes into a stub near the code, followed by a branch back, and the faulting
//   instruction becomes a B to that stub.
// - If the code cannot be written, or no stub memory is within reach of a B, the entry's emulation runs on the
//   saved registers instead, every time the instruction faults.
//
// Instructions the table does not know keep the usual path: a Mach exception, then SIGILL.
//
// Nothing is patched before it faults; code is never scanned.
//
// DARLING_ARM64_INSN_EMU=0 in a program's environment turns all of this off (unknown instructions and the table's
// alike then take the usual path). DARLING_ARM64_INSN_EMU=trap keeps code as it is and emulates every time.

// Handles a SIGILL raised for the instruction at regs->pc. Returns true when the thread can resume with *regs
// (the instruction was patched and runs again, or it was emulated and PC moved past it), false when the
// instruction is not one it handles. Async-signal-safe.
//
// fpsimd is the FP/SIMD record of the signal frame (arm64_insn_emu_fpsimd()), or NULL if it has none; entries that
// need FP/SIMD registers do not emulate without it. Changes made to it are what the thread resumes with.
bool arm64_insn_emu_sigill(struct linux_gregset* regs, struct linux_fpsimd_context* fpsimd);

// The FP/SIMD record (FPSIMD_MAGIC) among the records of a signal frame's __reserved area, or NULL.
struct linux_fpsimd_context* arm64_insn_emu_fpsimd(struct linux_mcontext* mcontext);

// The registers an emulation works on: the general-purpose ones, and the FP/SIMD ones (NULL when the signal frame
// has none; an emulation that needs them then returns false).
struct arm64_insn_state
{
	struct linux_gregset* regs;
	struct linux_fpsimd_context* fpsimd;
};

// The longest instruction sequence a table entry may produce (the branch back is not counted).
#define ARM64_INSN_EMU_MAX_SEQ 64

// A replacement sequence being built. Sequences must be position-independent: branches inside the sequence are
// fine, PC-relative references to anything outside it are not (the sequence runs either at the faulting address
// or in a stub, wherever that is). The core appends the branch back to the instruction after the faulting one.
struct arm64_insn_seq
{
	uint32_t insn[ARM64_INSN_EMU_MAX_SEQ + 1]; // with room for the branch back
	unsigned count;
	bool overflow;
	// bytes by which the sequence has lowered SP so far (arm64_insn_save())
	unsigned frame;
	// registers saved by arm64_insn_save(), bit n for Xn (saved) or Qn (saved_v), and whether NZCV was
	uint32_t saved;
	uint32_t saved_v;
	bool saved_nzcv;
};

struct arm64_insn_entry
{
	// the instruction is this entry's when (insn & mask) == match
	uint32_t mask;
	uint32_t match;
	// the mnemonic, and the Arm architecture feature that adds the instruction
	const char* name;
	const char* feature;
	// Appends the instructions that do what insn does to seq. Returns false if it cannot (seq is then
	// discarded). NULL: never patched, always emulated.
	bool (*replace)(uint32_t insn, struct arm64_insn_seq* seq);
	// Performs insn on the saved registers and moves state->regs->pc past it. Returns false if it cannot. Used
	// only when patching is impossible. NULL: no emulation.
	bool (*emulate)(uint32_t insn, struct arm64_insn_state* state);
};

// The table is in groups, one file each (arm64_insn_table*.c); arm64_insn_table.c lists them. Lookup takes the
// first entry that matches, in the order of the groups and of the entries in them.
struct arm64_insn_group
{
	const struct arm64_insn_entry* entries;
	const unsigned* count;
};

extern const struct arm64_insn_group arm64_insn_groups[];
extern const unsigned arm64_insn_group_count;

// Declares a group's table, as its file defines it: const struct arm64_insn_entry arm64_insn_table_<name>[] and
// const unsigned arm64_insn_table_<name>_count.
#define ARM64_INSN_GROUP(name) \
	extern const struct arm64_insn_entry arm64_insn_table_##name[]; \
	extern const unsigned arm64_insn_table_##name##_count

// Fields of an instruction word.
static inline uint32_t arm64_insn_bits(uint32_t insn, unsigned lsb, unsigned width)
{
	return (insn >> lsb) & ((1u << width) - 1);
}

static inline int64_t arm64_insn_sbits(uint32_t insn, unsigned lsb, unsigned width)
{
	uint64_t value = arm64_insn_bits(insn, lsb, width);
	uint64_t sign = 1ull << (width - 1);
	return (int64_t) ((value ^ sign) - sign);
}

static inline unsigned arm64_insn_rt(uint32_t insn) { return insn & 0x1f; }
static inline unsigned arm64_insn_rn(uint32_t insn) { return (insn >> 5) & 0x1f; }

// Register 31 is SP as the base of a load or store, and in ADD/SUB (immediate); elsewhere it is the zero register.
#define ARM64_REG_SP_OR_ZR 31

// ---- helpers for emulations ------------------------------------------------------------------------------------

// The general-purpose register n as a base (31: SP) or as a value (31: zero).
static inline uint64_t arm64_insn_base(const struct arm64_insn_state* state, unsigned n)
{
	return n == ARM64_REG_SP_OR_ZR ? state->regs->sp : state->regs->regs[n];
}

static inline uint64_t arm64_insn_xreg(const struct arm64_insn_state* state, unsigned n)
{
	return n == ARM64_REG_SP_OR_ZR ? 0 : state->regs->regs[n];
}

// Writes register n (31, the zero register: nothing).
static inline void arm64_insn_set_xreg(struct arm64_insn_state* state, unsigned n, uint64_t value)
{
	if (n != ARM64_REG_SP_OR_ZR)
		state->regs->regs[n] = value;
}

// NZCV, in bits 31-28 as in PSTATE and the NZCV system register.
static inline uint32_t arm64_insn_nzcv(const struct arm64_insn_state* state)
{
	return (uint32_t) state->regs->pstate & 0xf0000000u;
}

static inline void arm64_insn_set_nzcv(struct arm64_insn_state* state, uint32_t nzcv)
{
	state->regs->pstate = (state->regs->pstate & ~0xf0000000ull) | (nzcv & 0xf0000000u);
}

// SIMD&FP register n, all 128 bits (state->fpsimd must not be NULL). Lane i of size 1 << size bytes is at byte
// offset i << size (little-endian).
static inline void* arm64_insn_vreg(struct arm64_insn_state* state, unsigned n)
{
	return &state->fpsimd->vregs[n];
}

// Runs host floating-point code as the faulting thread would: arm64_insn_fp_begin() sets the host FPCR to the
// thread's and clears the host FPSR; arm64_insn_fp_end() adds the exception flags the host raised meanwhile to the
// thread's FPSR and puts the host's FPCR and FPSR back. Between the two, plain C floating-point arithmetic and
// conversions (Armv8.0 instructions) round, flush and raise flags under the thread's FPCR.
//
// The compiler does not know that these change how arithmetic behaves, and may move register-only arithmetic across
// them: pass the operands through ARM64_INSN_FP_OPAQUE() after arm64_insn_fp_begin() and the results through it
// before arm64_insn_fp_end().
#define ARM64_INSN_FP_OPAQUE(x) __asm__ volatile("" : "+w"(x))

struct arm64_insn_fp_saved
{
	uint64_t fpcr, fpsr;
};

static inline struct arm64_insn_fp_saved arm64_insn_fp_begin(const struct arm64_insn_state* state)
{
	struct arm64_insn_fp_saved saved;
	__asm__ volatile("mrs %0, fpcr" : "=r"(saved.fpcr));
	__asm__ volatile("mrs %0, fpsr" : "=r"(saved.fpsr));
	__asm__ volatile("msr fpcr, %0" : : "r"((uint64_t) state->fpsimd->fpcr) : "memory");
	__asm__ volatile("msr fpsr, xzr" : : : "memory");
	return saved;
}

static inline void arm64_insn_fp_end(struct arm64_insn_state* state, struct arm64_insn_fp_saved saved)
{
	uint64_t raised;
	__asm__ volatile("mrs %0, fpsr" : "=r"(raised) : : "memory");
	state->fpsimd->fpsr |= (uint32_t) raised;
	__asm__ volatile("msr fpsr, %0" : : "r"(saved.fpsr) : "memory");
	__asm__ volatile("msr fpcr, %0" : : "r"(saved.fpcr) : "memory");
}

// Encoders (Arm Architecture Reference Manual, DDI 0487). size is log2 of the access size in bytes (0 byte,
// 1 halfword, 2 word, 3 doubleword). Register numbers are 0-31.

// LDAR{B,H} Wt / LDAR Xt, [Xn|SP]
static inline uint32_t arm64_enc_ldar(unsigned size, unsigned rt, unsigned rn)
{
	return 0x08dffc00u | (size << 30) | (rn << 5) | rt;
}

// STLR{B,H} Wt / STLR Xt, [Xn|SP]
static inline uint32_t arm64_enc_stlr(unsigned size, unsigned rt, unsigned rn)
{
	return 0x089ffc00u | (size << 30) | (rn << 5) | rt;
}

// LDAXR{B,H} Wt / LDAXR Xt, [Xn|SP]
static inline uint32_t arm64_enc_ldaxr(unsigned size, unsigned rt, unsigned rn)
{
	return 0x085ffc00u | (size << 30) | (rn << 5) | rt;
}

// STLXR{B,H} Ws, Wt / STLXR Ws, Xt, [Xn|SP]
static inline uint32_t arm64_enc_stlxr(unsigned size, unsigned rs, unsigned rt, unsigned rn)
{
	return 0x0800fc00u | (size << 30) | (rs << 16) | (rn << 5) | rt;
}

// ADD Xd|SP, Xn|SP, #imm12 and SUB Xd|SP, Xn|SP, #imm12 (0 <= imm12 < 4096; flags unchanged)
static inline uint32_t arm64_enc_add_imm(unsigned rd, unsigned rn, uint32_t imm12)
{
	return 0x91000000u | (imm12 << 10) | (rn << 5) | rd;
}

static inline uint32_t arm64_enc_sub_imm(unsigned rd, unsigned rn, uint32_t imm12)
{
	return 0xd1000000u | (imm12 << 10) | (rn << 5) | rd;
}

// SXTB/SXTH/SXTW: sign-extends the low (8 << from_size) bits of Wn into Wd (to64 false) or Xd (to64 true)
static inline uint32_t arm64_enc_sxt(unsigned from_size, bool to64, unsigned rd, unsigned rn)
{
	uint32_t imms = (8u << from_size) - 1;
	return (to64 ? 0x93400000u : 0x13000000u) | (imms << 10) | (rn << 5) | rd;
}

// STR Xt, [Xn|SP, #offset] and LDR Xt, [Xn|SP, #offset] (offset a multiple of 8, below 32768)
static inline uint32_t arm64_enc_str_x(unsigned rt, unsigned rn, uint32_t offset)
{
	return 0xf9000000u | ((offset / 8) << 10) | (rn << 5) | rt;
}

static inline uint32_t arm64_enc_ldr_x(unsigned rt, unsigned rn, uint32_t offset)
{
	return 0xf9400000u | ((offset / 8) << 10) | (rn << 5) | rt;
}

// STR Qt, [Xn|SP, #offset] and LDR Qt, [Xn|SP, #offset] (offset a multiple of 16, below 65536)
static inline uint32_t arm64_enc_str_q(unsigned rt, unsigned rn, uint32_t offset)
{
	return 0x3d800000u | ((offset / 16) << 10) | (rn << 5) | rt;
}

static inline uint32_t arm64_enc_ldr_q(unsigned rt, unsigned rn, uint32_t offset)
{
	return 0x3dc00000u | ((offset / 16) << 10) | (rn << 5) | rt;
}

// MRS Xt, NZCV and MSR NZCV, Xt
static inline uint32_t arm64_enc_mrs_nzcv(unsigned rt) { return 0xd53b4200u | rt; }
static inline uint32_t arm64_enc_msr_nzcv(unsigned rt) { return 0xd51b4200u | rt; }

// B, CBZ/CBNZ (64-bit register) and B.cond, by an offset in instructions from the branch itself
static inline uint32_t arm64_enc_b(int32_t insns)
{
	return 0x14000000u | ((uint32_t) insns & 0x03ffffffu);
}

static inline uint32_t arm64_enc_cbz(bool nonzero, unsigned rt, int32_t insns)
{
	return (nonzero ? 0xb5000000u : 0xb4000000u) | (((uint32_t) insns & 0x7ffffu) << 5) | rt;
}

static inline uint32_t arm64_enc_b_cond(unsigned cond, int32_t insns)
{
	return 0x54000000u | (((uint32_t) insns & 0x7ffffu) << 5) | cond;
}

// Building sequences (arm64_insn_emu.c).

// Appends one instruction.
void arm64_insn_emit(struct arm64_insn_seq* seq, uint32_t insn);

// A register from x9-x17 outside avoid (bit n for Xn), for use as scratch after arm64_insn_save(). avoid must
// leave one of them free (a sequence that needs more scratch registers than that must pick them itself).
unsigned arm64_insn_scratch(uint32_t avoid);

// Saves the registers of mask (bit n for Xn), and NZCV if nzcv is true (which needs a register in mask), on the
// stack below the 128-byte red zone of Darwin's arm64 ABI: lowers SP by the red zone plus the save area. Once per
// sequence; arm64_insn_restore() undoes it and must come last.
void arm64_insn_save(struct arm64_insn_seq* seq, uint32_t mask, bool nzcv);
// The same, with the SIMD&FP registers of vmask (bit n for Qn, all 128 bits) as well.
void arm64_insn_save_v(struct arm64_insn_seq* seq, uint32_t mask, uint32_t vmask, bool nzcv);
void arm64_insn_restore(struct arm64_insn_seq* seq);

// A SIMD&FP register outside avoid (bit n for Vn), for use as scratch after arm64_insn_save_v(). avoid must
// leave one free.
unsigned arm64_insn_scratch_v(uint32_t avoid);

// Xd = Xn + offset, where Xn 31 is the SP the faulting instruction saw (accounting for a frame the sequence
// pushed). |offset| plus the frame must stay below 4096. Flags are unchanged.
void arm64_insn_emit_address(struct arm64_insn_seq* seq, unsigned rd, unsigned rn, int64_t offset);

#endif // arm64

#endif // _DARLING_ARM64_INSN_EMU_H_
