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

// Instructions that Darling makes work on arm64 hosts whose CPU lacks them (see arm64_insn_emu.h for how).
// Encodings and behaviour are from the Arm Architecture Reference Manual for A-profile (DDI 0487).
//
// Adding an instruction
// ---------------------
// Add one entry to the table of the instruction's group (arm64_insn_table_<group>.c; this file has the FEAT_LRCPC
// group and the list of groups):
//
// - mask and match: the bits that identify the instruction, and their values. Fixed fields belong in the mask;
//   register and immediate fields do not.
// - name and feature: the mnemonic and the FEAT_* that adds it.
// - replace: appends to the sequence the instructions that do what the faulting one did, using only instructions of
//   the Armv8.0 baseline. It decides nothing else: when the sequence is one instruction, the core writes it over the
//   faulting one; when it is longer, the core puts it in a stub with a branch back and writes a B to the stub. Use
//   the field helpers and encoders of arm64_insn_emu.h, and its save/restore for scratch registers. Any register
//   the sequence changes beyond what the instruction itself writes must be saved and restored; so must NZCV, when
//   anything in the sequence sets flags. Instructions often share one function that reads size and register fields
//   from the word.
// - emulate: does the same on the saved registers and moves PC on. It runs only where code cannot be patched (and
//   with DARLING_ARM64_INSN_EMU=trap), so keep it simple; it may be NULL if there is no sensible way.
//
// Then add cases to the guest test (tests/arm64-insn-emu in Darling) that run the instruction with several
// registers, the SP base and the register-31 cases, and compare with results computed without it.
//
// LSE atomics (FEAT_LSE: CAS*, CASP*, SWP*, LDADD* and the other LD<op>*, ST<op>*) fit the same scheme: replace
// builds an exclusive-access retry loop that the core puts in a stub. For LDADDAL Ws, Wt, [Xn], for example:
// save three scratch registers (Xa for the old value, Xb for the sum, Xc for the STLXR status), and NZCV when the loop
// compares (CAS, LDSMAX...), with arm64_insn_save(); if Xn is SP, compute the base into a fourth scratch register
// first, since the save moved SP. Then
//
//     loop: LDAXR  Wa, [Xn]          (LDXR without acquire for the plain forms)
//           ADD    Wb, Wa, Ws
//           STLXR  Wc, Wb, [Xn]      (STXR without release; the status register Wc must differ from the data
//                                     and the base, which the architecture leaves CONSTRAINED UNPREDICTABLE)
//           CBNZ   Wc, loop
//           MOV    Wt, Wa            (unless Rt is 31)
//
// and arm64_insn_restore(). Nothing but registers may be touched between the exclusive load and store (no stack
// accesses, which could clear the monitor), so all scratch registers are saved before the loop. The branches inside
// the loop are relative to the sequence, which keeps it position-independent. CAS ends the loop early when the
// compare fails (B.NE out of it, then CLREX). The emulation fallback can use the compiler's __atomic builtins, which
// the Armv8.0 baseline also implements with exclusive loops.

#include <darling/emulation/linux_premigration/signal/arm64_insn_emu.h>

#if defined(__aarch64__) || defined(__arm64__)

// ---- helpers for the emulations --------------------------------------------------------------------------------

static uint64_t read_base(const struct linux_gregset* regs, unsigned rn)
{
	return rn == ARM64_REG_SP_OR_ZR ? regs->sp : regs->regs[rn];
}

static uint64_t read_value(const struct linux_gregset* regs, unsigned rt)
{
	return rt == ARM64_REG_SP_OR_ZR ? 0 : regs->regs[rt];
}

static void write_result(struct linux_gregset* regs, unsigned rt, uint64_t value)
{
	if (rt != ARM64_REG_SP_OR_ZR)
		regs->regs[rt] = value;
}

// A load-acquire of 1 << size bytes, zero-extended. The compiler implements it with LDAR*, which is stronger
// (RCsc) than the RCpc acquire of LDAPR*, and so is a correct implementation of it.
static uint64_t load_acquire(uint64_t address, unsigned size)
{
	switch (size)
	{
		case 0: return __atomic_load_n((const volatile uint8_t*) address, __ATOMIC_ACQUIRE);
		case 1: return __atomic_load_n((const volatile uint16_t*) address, __ATOMIC_ACQUIRE);
		case 2: return __atomic_load_n((const volatile uint32_t*) address, __ATOMIC_ACQUIRE);
		default: return __atomic_load_n((const volatile uint64_t*) address, __ATOMIC_ACQUIRE);
	}
}

static void store_release(uint64_t address, unsigned size, uint64_t value)
{
	switch (size)
	{
		case 0: __atomic_store_n((volatile uint8_t*) address, (uint8_t) value, __ATOMIC_RELEASE); break;
		case 1: __atomic_store_n((volatile uint16_t*) address, (uint16_t) value, __ATOMIC_RELEASE); break;
		case 2: __atomic_store_n((volatile uint32_t*) address, (uint32_t) value, __ATOMIC_RELEASE); break;
		default: __atomic_store_n((volatile uint64_t*) address, value, __ATOMIC_RELEASE); break;
	}
}

static uint64_t sign_extend(uint64_t value, unsigned from_size, bool to64)
{
	unsigned bits = 8u << from_size;
	uint64_t sign = 1ull << (bits - 1);
	uint64_t extended = ((value & ((sign << 1) - 1)) ^ sign) - sign;
	return to64 ? extended : (uint32_t) extended;
}

// ---- FEAT_LRCPC: LDAPR, LDAPRB, LDAPRH -------------------------------------------------------------------------
// size 111000 1 0 1 11111 1 100 00 Rn Rt: Load-Acquire RCpc of 1 << size bytes from [Xn|SP], zero-extended.
// LDAR* (Armv8.0) with the same operands has RCsc semantics, which are stronger.

static bool ldapr_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	arm64_insn_emit(seq, arm64_enc_ldar(arm64_insn_bits(insn, 30, 2), arm64_insn_rt(insn), arm64_insn_rn(insn)));
	return true;
}

static bool ldapr_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct linux_gregset* regs = state->regs;
	unsigned size = arm64_insn_bits(insn, 30, 2);
	write_result(regs, arm64_insn_rt(insn), load_acquire(read_base(regs, arm64_insn_rn(insn)), size));
	regs->pc += 4;
	return true;
}

// ---- FEAT_LRCPC2: LDAPUR*, STLUR* ------------------------------------------------------------------------------
// size 011001 opc 0 imm9 00 Rn Rt: the access is at Xn|SP + imm9 (signed, unscaled).
//   opc 00: STLUR*, store-release of 1 << size bytes of Wt/Xt
//   opc 01: LDAPUR*, load-acquire RCpc, zero-extended
//   opc 10: LDAPURS* to Xt, sign-extended to 64 bits
//   opc 11: LDAPURS* to Wt, sign-extended to 32 bits

static bool ldapur_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned size = arm64_insn_bits(insn, 30, 2);
	unsigned opc = arm64_insn_bits(insn, 22, 2);
	unsigned rt = arm64_insn_rt(insn);
	unsigned rn = arm64_insn_rn(insn);
	int64_t offset = arm64_insn_sbits(insn, 12, 9);
	bool sign = opc >= 2;
	bool to64 = opc == 2;

	if (offset == 0)
	{
		arm64_insn_emit(seq, arm64_enc_ldar(size, rt, rn));
	}
	else if (rt != ARM64_REG_SP_OR_ZR)
	{
		// the destination holds the address until the load replaces it (also when it is the base)
		arm64_insn_emit_address(seq, rt, rn, offset);
		arm64_insn_emit(seq, arm64_enc_ldar(size, rt, rt));
	}
	else
	{
		// a load into the zero register, for its ordering only: the address needs a scratch register
		unsigned scratch = arm64_insn_scratch(1u << rn);
		arm64_insn_save(seq, 1u << scratch, false);
		arm64_insn_emit_address(seq, scratch, rn, offset);
		arm64_insn_emit(seq, arm64_enc_ldar(size, ARM64_REG_SP_OR_ZR, scratch));
		arm64_insn_restore(seq);
	}

	if (sign && rt != ARM64_REG_SP_OR_ZR)
		arm64_insn_emit(seq, arm64_enc_sxt(size, to64, rt, rt));
	return true;
}

static bool ldapur_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct linux_gregset* regs = state->regs;
	unsigned size = arm64_insn_bits(insn, 30, 2);
	unsigned opc = arm64_insn_bits(insn, 22, 2);
	uint64_t address = read_base(regs, arm64_insn_rn(insn)) + (uint64_t) arm64_insn_sbits(insn, 12, 9);
	uint64_t value = load_acquire(address, size);

	if (opc >= 2)
		value = sign_extend(value, size, opc == 2);
	write_result(regs, arm64_insn_rt(insn), value);
	regs->pc += 4;
	return true;
}

static bool stlur_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned size = arm64_insn_bits(insn, 30, 2);
	unsigned rt = arm64_insn_rt(insn);
	unsigned rn = arm64_insn_rn(insn);
	int64_t offset = arm64_insn_sbits(insn, 12, 9);

	if (offset == 0)
	{
		arm64_insn_emit(seq, arm64_enc_stlr(size, rt, rn));
		return true;
	}

	// the value register must keep its value: the address goes into a saved scratch register
	unsigned scratch = arm64_insn_scratch((1u << rt) | (1u << rn));
	arm64_insn_save(seq, 1u << scratch, false);
	arm64_insn_emit_address(seq, scratch, rn, offset);
	arm64_insn_emit(seq, arm64_enc_stlr(size, rt, scratch));
	arm64_insn_restore(seq);
	return true;
}

static bool stlur_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct linux_gregset* regs = state->regs;
	unsigned size = arm64_insn_bits(insn, 30, 2);
	uint64_t address = read_base(regs, arm64_insn_rn(insn)) + (uint64_t) arm64_insn_sbits(insn, 12, 9);

	store_release(address, size, read_value(regs, arm64_insn_rt(insn)));
	regs->pc += 4;
	return true;
}

// ---- the table -------------------------------------------------------------------------------------------------

#define LDAPR_MASK 0xfffffc00u
#define LRCPC2_MASK 0xffe00c00u

const struct arm64_insn_entry arm64_insn_table_lrcpc[] = {
	{ LDAPR_MASK, 0x38bfc000u, "LDAPRB", "FEAT_LRCPC", ldapr_replace, ldapr_emulate },
	{ LDAPR_MASK, 0x78bfc000u, "LDAPRH", "FEAT_LRCPC", ldapr_replace, ldapr_emulate },
	{ LDAPR_MASK, 0xb8bfc000u, "LDAPR (32-bit)", "FEAT_LRCPC", ldapr_replace, ldapr_emulate },
	{ LDAPR_MASK, 0xf8bfc000u, "LDAPR (64-bit)", "FEAT_LRCPC", ldapr_replace, ldapr_emulate },

	{ LRCPC2_MASK, 0x19000000u, "STLURB", "FEAT_LRCPC2", stlur_replace, stlur_emulate },
	{ LRCPC2_MASK, 0x19400000u, "LDAPURB", "FEAT_LRCPC2", ldapur_replace, ldapur_emulate },
	{ LRCPC2_MASK, 0x19800000u, "LDAPURSB (64-bit)", "FEAT_LRCPC2", ldapur_replace, ldapur_emulate },
	{ LRCPC2_MASK, 0x19c00000u, "LDAPURSB (32-bit)", "FEAT_LRCPC2", ldapur_replace, ldapur_emulate },
	{ LRCPC2_MASK, 0x59000000u, "STLURH", "FEAT_LRCPC2", stlur_replace, stlur_emulate },
	{ LRCPC2_MASK, 0x59400000u, "LDAPURH", "FEAT_LRCPC2", ldapur_replace, ldapur_emulate },
	{ LRCPC2_MASK, 0x59800000u, "LDAPURSH (64-bit)", "FEAT_LRCPC2", ldapur_replace, ldapur_emulate },
	{ LRCPC2_MASK, 0x59c00000u, "LDAPURSH (32-bit)", "FEAT_LRCPC2", ldapur_replace, ldapur_emulate },
	{ LRCPC2_MASK, 0x99000000u, "STLUR (32-bit)", "FEAT_LRCPC2", stlur_replace, stlur_emulate },
	{ LRCPC2_MASK, 0x99400000u, "LDAPUR (32-bit)", "FEAT_LRCPC2", ldapur_replace, ldapur_emulate },
	{ LRCPC2_MASK, 0x99800000u, "LDAPURSW", "FEAT_LRCPC2", ldapur_replace, ldapur_emulate },
	{ LRCPC2_MASK, 0xd9000000u, "STLUR (64-bit)", "FEAT_LRCPC2", stlur_replace, stlur_emulate },
	{ LRCPC2_MASK, 0xd9400000u, "LDAPUR (64-bit)", "FEAT_LRCPC2", ldapur_replace, ldapur_emulate },
};

const unsigned arm64_insn_table_lrcpc_count = sizeof(arm64_insn_table_lrcpc) / sizeof(arm64_insn_table_lrcpc[0]);

// ---- the groups ------------------------------------------------------------------------------------------------

ARM64_INSN_GROUP(lrcpc);
ARM64_INSN_GROUP(lse);
ARM64_INSN_GROUP(misc);
ARM64_INSN_GROUP(crypto);
ARM64_INSN_GROUP(simd);
ARM64_INSN_GROUP(fp);
ARM64_INSN_GROUP(fp16);

#define GROUP(name) { arm64_insn_table_##name, &arm64_insn_table_##name##_count }

const struct arm64_insn_group arm64_insn_groups[] = {
	GROUP(lrcpc),  // FEAT_LRCPC, FEAT_LRCPC2 (this file)
	GROUP(lse),    // FEAT_LSE (arm64_insn_table_lse.c)
	GROUP(misc),   // FEAT_FlagM, FEAT_FlagM2, FEAT_SB, FEAT_DIT, FEAT_DPB, FEAT_DPB2, FEAT_ECV, FEAT_WFxT, FEAT_PAuth
	GROUP(crypto), // FEAT_AES, FEAT_PMULL, FEAT_SHA1, FEAT_SHA256, FEAT_SHA512, FEAT_SHA3
	GROUP(simd),   // FEAT_RDM, FEAT_DotProd, FEAT_I8MM
	GROUP(fp),     // FEAT_JSCVT, FEAT_FRINTTS, FEAT_FCMA, FEAT_FHM, FEAT_BF16
	GROUP(fp16),   // FEAT_FP16
};

const unsigned arm64_insn_group_count = sizeof(arm64_insn_groups) / sizeof(arm64_insn_groups[0]);

#endif // arm64
