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

// FEAT_RDM, FEAT_DotProd and FEAT_I8MM (see arm64_insn_table.c for how to add an instruction).

#include <darling/emulation/linux_premigration/signal/arm64_insn_emu.h>

#if defined(__aarch64__) || defined(__arm64__)

// ---- helpers for the emulations --------------------------------------------------------------------------------

#define FPSR_QC (1u << 27)

// A whole V register (lane i of esize bits is bits esize * i and up), and lane i as a signed or unsigned value.
static __uint128_t vread(struct arm64_insn_state* state, unsigned n)
{
	__uint128_t value;
	__builtin_memcpy(&value, arm64_insn_vreg(state, n), 16);
	return value;
}

static void vwrite(struct arm64_insn_state* state, unsigned n, __uint128_t value)
{
	__builtin_memcpy(arm64_insn_vreg(state, n), &value, 16);
}

static int64_t lane_get(__uint128_t v, unsigned esize, unsigned i, bool is_signed)
{
	uint64_t bits = (uint64_t) (v >> (esize * i)) & ((1ull << esize) - 1);
	uint64_t sign = is_signed ? 1ull << (esize - 1) : 0;
	return (int64_t) ((bits ^ sign) - sign);
}

static __uint128_t lane_put(unsigned esize, unsigned i, uint64_t value)
{
	return (__uint128_t) (value & ((1ull << esize) - 1)) << (esize * i);
}

// ---- encoders (AdvSIMD, Armv8.0) -------------------------------------------------------------------------------
// q: 0 for the 64-bit arrangement (or the lower half of the source, for the long and narrow forms), 1 for 128 bits
// (the upper half: SMULL2, SSHLL2, SQRSHRN2...).

#define SIMD_SMULL 0x0e20c000u  // SMULL{2} Vd.<2w>, Vn.<w>, Vm.<w>
#define SIMD_UMULL 0x2e20c000u
#define SIMD_SMLAL 0x0e208000u
#define SIMD_SMLSL 0x0e20a000u
#define SIMD_ADDP 0x0e20bc00u   // ADDP, ADD, MUL Vd.T, Vn.T, Vm.T
#define SIMD_ADD 0x0e208400u
#define SIMD_MUL 0x0e209c00u
#define SIMD_SADDLP 0x0e202800u // SADDLP/UADDLP Vd.<2w>, Vn.<w>
#define SIMD_UADDLP 0x2e202800u
#define SIMD_SSHLL 0x0f00a400u  // SSHLL/USHLL{2} Vd.<2w>, Vn.<w>, #shift
#define SIMD_USHLL 0x2f00a400u
#define SIMD_SQRSHRN 0x0f009c00u // SQRSHRN{2} Vd.<w>, Vn.<2w>, #shift
#define SIMD_SQRSHRN_SCALAR 0x5f009c00u
#define SIMD_SMLAL_ELEM 0x0f002000u // SMLAL/SMLSL{2} Vd.<2w>, Vn.<w>, Vm.<Ts>[index]
#define SIMD_SMLSL_ELEM 0x0f006000u

// the three-register forms; size is log2 of the (narrower) element size in bytes
static uint32_t simd_3(uint32_t op, bool q, unsigned size, unsigned rd, unsigned rn, unsigned rm)
{
	return op | ((uint32_t) q << 30) | (size << 22) | (rm << 16) | (rn << 5) | rd;
}

static uint32_t simd_2(uint32_t op, bool q, unsigned size, unsigned rd, unsigned rn)
{
	return simd_3(op, q, size, rd, rn, 0);
}

// SSHLL/USHLL: immh:immb = esize + shift (esize of the source elements, in bits)
static uint32_t simd_shll(uint32_t op, bool q, unsigned esize, unsigned shift, unsigned rd, unsigned rn)
{
	return op | ((uint32_t) q << 30) | ((esize + shift) << 16) | (rn << 5) | rd;
}

// SQRSHRN (vector and scalar): immh:immb = 2 * esize - shift (esize of the result elements)
static uint32_t simd_shrn(uint32_t op, bool q, unsigned esize, unsigned shift, unsigned rd, unsigned rn)
{
	return op | ((uint32_t) q << 30) | ((2 * esize - shift) << 16) | (rn << 5) | rd;
}

// DUP Vd.4S, Vn.S[index]
static uint32_t simd_dup_s(unsigned rd, unsigned rn, unsigned index)
{
	return 0x4e000400u | (((index << 3) | 4) << 16) | (rn << 5) | rd;
}

// EXT Vd.16B, Vn.16B, Vm.16B, #imm4
static uint32_t simd_ext(unsigned rd, unsigned rn, unsigned rm, unsigned imm4)
{
	return 0x6e000000u | (rm << 16) | (imm4 << 11) | (rn << 5) | rd;
}

// Picks count scratch V registers outside avoid (bit n for Vn) into out[], and saves them.
static void save_scratch_v(struct arm64_insn_seq* seq, uint32_t avoid, unsigned count, unsigned* out)
{
	uint32_t vmask = 0;
	for (unsigned i = 0; i < count; i++)
	{
		out[i] = arm64_insn_scratch_v(avoid | vmask);
		vmask |= 1u << out[i];
	}
	arm64_insn_save_v(seq, 0, vmask, false);
}

// ---- FEAT_RDM: SQRDMLAH, SQRDMLSH ------------------------------------------------------------------------------
// vector:            0 Q 1 01110 size 0 Rm 1000 S 1 Rn Rd
// scalar:            0 1 1 11110 size 0 Rm 1000 S 1 Rn Rd
// by element:        0 Q 1 01111 size L M Rm 11 S 1 H 0 Rn Rd
// by element scalar: 0 1 1 11111 size L M Rm 11 S 1 H 0 Rn Rd
// (S: 0 SQRDMLAH, 1 SQRDMLSH; size 01: 16-bit lanes, index H:L:M, Vm is 4 bits; size 10: 32-bit lanes, index H:L,
// Vm is M:Rm.) Each lane: d = SignedSat((d << esize) +- 2 * n * m + (1 << (esize - 1))) >> esize), QC on saturation.
//
// Halving everything gives the same result with sums that fit in 2 * esize bits:
//   d = SignedSat(((d << (esize - 1)) +- n * m + (1 << (esize - 2))) >> (esize - 1))
// which is SSHLL #esize-1, SMLAL/SMLSL and SQRSHRN #esize-1 in Armv8.0.

struct rdm_form
{
	bool scalar, element, sub;
	unsigned size; // 1 or 2
	unsigned rd, rn, rm, index;
	bool q;
};

static struct rdm_form rdm_decode(uint32_t insn)
{
	struct rdm_form f;
	f.scalar = arm64_insn_bits(insn, 28, 1);
	f.element = arm64_insn_bits(insn, 24, 1);
	f.sub = arm64_insn_bits(insn, f.element ? 13 : 11, 1);
	f.size = arm64_insn_bits(insn, 22, 2);
	f.q = arm64_insn_bits(insn, 30, 1);
	f.rd = arm64_insn_rt(insn);
	f.rn = arm64_insn_rn(insn);
	f.index = 0;
	if (!f.element)
		f.rm = arm64_insn_bits(insn, 16, 5);
	else if (f.size == 1)
	{
		f.rm = arm64_insn_bits(insn, 16, 4);
		f.index = (arm64_insn_bits(insn, 11, 1) << 2) | arm64_insn_bits(insn, 20, 2);
	}
	else
	{
		f.rm = arm64_insn_bits(insn, 16, 5);
		f.index = (arm64_insn_bits(insn, 11, 1) << 1) | arm64_insn_bits(insn, 21, 1);
	}
	return f;
}

// SSHLL{2} t, Vd, #esize-1; SMLAL{2}/SMLSL{2} t, Vn, Vm (or Vm[index]); SQRSHRN{2} Vd, t, #esize-1. With Q=1 both
// halves are computed before Vd is written (it may be Vn or Vm). The scalar forms run SSHLL and SMLAL on all lanes
// (they cannot saturate) and narrow lane 0 only, with the scalar SQRSHRN, which also clears the rest of Vd.
static bool rdm_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	struct rdm_form f = rdm_decode(insn);
	unsigned esize = 8u << f.size;
	unsigned shift = esize - 1;
	unsigned halves = !f.scalar && f.q ? 2 : 1;
	unsigned t[2];

	save_scratch_v(seq, (1u << f.rd) | (1u << f.rn) | (1u << f.rm), halves, t);
	for (unsigned h = 0; h < halves; h++)
	{
		arm64_insn_emit(seq, simd_shll(SIMD_SSHLL, h, esize, shift, t[h], f.rd));
		if (f.element)
			arm64_insn_emit(seq, (f.sub ? SIMD_SMLSL_ELEM : SIMD_SMLAL_ELEM) | ((uint32_t) h << 30)
					| (insn & 0x00ff0800u) | (f.rn << 5) | t[h]);
		else
			arm64_insn_emit(seq, simd_3(f.sub ? SIMD_SMLSL : SIMD_SMLAL, h, f.size, t[h], f.rn, f.rm));
	}
	if (f.scalar)
		arm64_insn_emit(seq, simd_shrn(SIMD_SQRSHRN_SCALAR, false, esize, shift, f.rd, t[0]));
	else
		for (unsigned h = 0; h < halves; h++)
			arm64_insn_emit(seq, simd_shrn(SIMD_SQRSHRN, h, esize, shift, f.rd, t[h]));
	arm64_insn_restore(seq);
	return true;
}

static bool rdm_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;

	struct rdm_form f = rdm_decode(insn);
	unsigned esize = 8u << f.size;
	unsigned lanes = f.scalar ? 1 : (f.q ? 128 : 64) / esize;
	int64_t max = (1ll << (esize - 1)) - 1, min = -max - 1;
	__uint128_t d = vread(state, f.rd), n = vread(state, f.rn), m = vread(state, f.rm), result = 0;
	bool saturated = false;

	for (unsigned i = 0; i < lanes; i++)
	{
		int64_t product = lane_get(n, esize, i, true) * lane_get(m, esize, f.element ? f.index : i, true);
		int64_t accum = lane_get(d, esize, i, true) * (1ll << (esize - 1));
		accum = (f.sub ? accum - product : accum + product) + (1ll << (esize - 2));
		accum >>= esize - 1; // arithmetic: floor
		if (accum > max)
		{
			accum = max;
			saturated = true;
		}
		else if (accum < min)
		{
			accum = min;
			saturated = true;
		}
		result |= lane_put(esize, i, (uint64_t) accum);
	}
	vwrite(state, f.rd, result);
	if (saturated)
		state->fpsimd->fpsr |= FPSR_QC;
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_DotProd and FEAT_I8MM: SDOT, UDOT, USDOT, SUDOT ------------------------------------------------------
// vector:     0 Q U 01110 10 0 Rm 1001 B 1 Rn Rd   (U B: 0 0 SDOT, 1 0 UDOT, 0 1 USDOT)
// by element: 0 Q U 01111 s0 L M Rm 111 B H 0 Rn Rd (B 0: U 0 SDOT, U 1 UDOT, s 1; B 1: U 0, s 1 USDOT, s 0 SUDOT)
// Each 32-bit lane i of Vd adds the four products of bytes 4i..4i+3 of Vn with those of Vm (by element: with bytes
// 4j..4j+3, j = H:L, of Vm, which is M:Rm). Wraps modulo 2^32; no saturation.

// SDOT/UDOT: {S,U}MULL{2} into .8H, {S,U}ADDLP to .4S (sums of two products), ADDP (sums of four), ADD to Vd.
// USDOT/SUDOT: the bytes are widened first ({U,S}XTL{2}, as USHLL/SSHLL #0) and multiplied with MUL .8H (an
// unsigned byte times a signed one fits in 16 bits), then SADDLP, ADDP, ADD. By element: Vm[index] is first
// broadcast to a scratch register with DUP .4S.
static bool dot_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	bool element = arm64_insn_bits(insn, 24, 1);
	bool u = arm64_insn_bits(insn, 29, 1);
	bool mixed = arm64_insn_bits(insn, element ? 12 : 11, 1);
	bool q = arm64_insn_bits(insn, 30, 1);
	unsigned index = (arm64_insn_bits(insn, 11, 1) << 1) | arm64_insn_bits(insn, 21, 1);
	unsigned rd = arm64_insn_rt(insn), rn = arm64_insn_rn(insn), rm = arm64_insn_bits(insn, 16, 5);
	unsigned t[3];
	unsigned count = mixed ? (q || element ? 3 : 2) : (q || element ? 2 : 1);

	save_scratch_v(seq, (1u << rd) | (1u << rn) | (1u << rm), count, t);
	if (element)
	{
		// the broadcast goes to the last scratch register, which the first half does not write
		arm64_insn_emit(seq, simd_dup_s(t[count - 1], rm, index));
		rm = t[count - 1];
	}

	unsigned halves = q ? 2 : 1;
	if (!mixed)
	{
		for (unsigned h = 0; h < halves; h++)
			arm64_insn_emit(seq, simd_3(u ? SIMD_UMULL : SIMD_SMULL, h, 0, t[h], rn, rm));
		for (unsigned h = 0; h < halves; h++)
			arm64_insn_emit(seq, simd_2(u ? SIMD_UADDLP : SIMD_SADDLP, true, 1, t[h], t[h]));
	}
	else
	{
		// USDOT: Vn unsigned, Vm signed; SUDOT (by element, size 00): the other way round
		bool n_unsigned = !element || arm64_insn_bits(insn, 23, 1);
		unsigned un = n_unsigned ? rn : rm, sg = n_unsigned ? rm : rn;
		for (unsigned h = 0; h < halves; h++)
		{
			// half 1 writes t[1] and t[2]; the broadcast in t[2] is read by the SXTL2/UXTL2 before it is replaced
			unsigned a = t[h], b = t[h + 1];
			arm64_insn_emit(seq, simd_shll(SIMD_USHLL, h, 8, 0, a, un));
			arm64_insn_emit(seq, simd_shll(SIMD_SSHLL, h, 8, 0, b, sg));
			arm64_insn_emit(seq, simd_3(SIMD_MUL, true, 1, a, a, b));
			arm64_insn_emit(seq, simd_2(SIMD_SADDLP, true, 1, a, a));
		}
	}
	arm64_insn_emit(seq, simd_3(SIMD_ADDP, true, 2, t[0], t[0], t[halves - 1]));
	arm64_insn_emit(seq, simd_3(SIMD_ADD, q, 2, rd, rd, t[0]));
	arm64_insn_restore(seq);
	return true;
}

static bool dot_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;

	bool element = arm64_insn_bits(insn, 24, 1);
	bool u = arm64_insn_bits(insn, 29, 1);
	bool mixed = arm64_insn_bits(insn, element ? 12 : 11, 1);
	bool n_signed, m_signed;
	if (!mixed)
		n_signed = m_signed = !u;
	else if (!element || arm64_insn_bits(insn, 23, 1))
	{
		n_signed = false; // USDOT
		m_signed = true;
	}
	else
	{
		n_signed = true; // SUDOT
		m_signed = false;
	}
	unsigned lanes = arm64_insn_bits(insn, 30, 1) ? 4 : 2;
	unsigned index = (arm64_insn_bits(insn, 11, 1) << 1) | arm64_insn_bits(insn, 21, 1);
	unsigned rd = arm64_insn_rt(insn);
	__uint128_t d = vread(state, rd), n = vread(state, arm64_insn_rn(insn));
	__uint128_t m = vread(state, arm64_insn_bits(insn, 16, 5)), result = 0;

	for (unsigned i = 0; i < lanes; i++)
	{
		uint32_t sum = (uint32_t) lane_get(d, 32, i, false);
		unsigned j = element ? index : i;
		for (unsigned k = 0; k < 4; k++)
			sum += (uint32_t) (lane_get(n, 8, 4 * i + k, n_signed) * lane_get(m, 8, 4 * j + k, m_signed));
		result |= lane_put(32, i, sum);
	}
	vwrite(state, rd, result);
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_I8MM: SMMLA, UMMLA, USMMLA ---------------------------------------------------------------------------
// 0 1 U 01110 100 Rm 1010 B 1 Rn Rd (U B: 0 0 SMMLA, 1 0 UMMLA, 0 1 USMMLA)
// Vn and Vm are 2x8 matrices of bytes (row r is bytes 8r..8r+7), Vd a 2x2 matrix of 32-bit lanes (lane 2i+j);
// Vd[i][j] += row i of Vn . row j of Vm. USMMLA: Vn unsigned, Vm signed.

// The four products of byte halves (row i of Vn times row j of Vm) as .8H, each reduced with {S,U}ADDLP and three
// ADDP to one lane, in the order (0,0) (0,1) (1,0) (1,1), then ADD to Vd. SMMLA/UMMLA: {S,U}MULL{2}, with the rows
// of Vm swapped by EXT for the cross products. USMMLA: UXTL{2} of Vn's rows, SXTL{2} of Vm's, MUL .8H.
static bool mmla_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	bool u = arm64_insn_bits(insn, 29, 1);
	bool mixed = arm64_insn_bits(insn, 11, 1);
	unsigned rd = arm64_insn_rt(insn), rn = arm64_insn_rn(insn), rm = arm64_insn_bits(insn, 16, 5);
	unsigned t[5];
	unsigned p00, p01, p10, p11;

	save_scratch_v(seq, (1u << rd) | (1u << rn) | (1u << rm), mixed ? 5 : 4, t);
	if (!mixed)
	{
		uint32_t mull = u ? SIMD_UMULL : SIMD_SMULL;
		p00 = t[0], p01 = t[1], p11 = t[2], p10 = t[3];
		arm64_insn_emit(seq, simd_ext(p10, rm, rm, 8));                  // p10 = Vm rows swapped
		arm64_insn_emit(seq, simd_3(mull, false, 0, p00, rn, rm));       // row 0 . row 0
		arm64_insn_emit(seq, simd_3(mull, false, 0, p01, rn, p10));      // row 0 . row 1
		arm64_insn_emit(seq, simd_3(mull, true, 0, p11, rn, rm));        // row 1 . row 1
		arm64_insn_emit(seq, simd_3(mull, true, 0, p10, rn, p10));       // row 1 . row 0
	}
	else
	{
		unsigned n0 = t[0], n1 = t[1], m0 = t[2], m1 = t[3];
		arm64_insn_emit(seq, simd_shll(SIMD_USHLL, false, 8, 0, n0, rn));
		arm64_insn_emit(seq, simd_shll(SIMD_USHLL, true, 8, 0, n1, rn));
		arm64_insn_emit(seq, simd_shll(SIMD_SSHLL, false, 8, 0, m0, rm));
		arm64_insn_emit(seq, simd_shll(SIMD_SSHLL, true, 8, 0, m1, rm));
		p00 = t[4], p01 = n0, p11 = m1, p10 = n1;
		arm64_insn_emit(seq, simd_3(SIMD_MUL, true, 1, p00, n0, m0));
		arm64_insn_emit(seq, simd_3(SIMD_MUL, true, 1, p01, n0, m1));
		arm64_insn_emit(seq, simd_3(SIMD_MUL, true, 1, p11, n1, m1));
		arm64_insn_emit(seq, simd_3(SIMD_MUL, true, 1, p10, n1, m0));
	}
	uint32_t addlp = u ? SIMD_UADDLP : SIMD_SADDLP;
	arm64_insn_emit(seq, simd_2(addlp, true, 1, p00, p00));
	arm64_insn_emit(seq, simd_2(addlp, true, 1, p01, p01));
	arm64_insn_emit(seq, simd_2(addlp, true, 1, p10, p10));
	arm64_insn_emit(seq, simd_2(addlp, true, 1, p11, p11));
	arm64_insn_emit(seq, simd_3(SIMD_ADDP, true, 2, p00, p00, p01));
	arm64_insn_emit(seq, simd_3(SIMD_ADDP, true, 2, p10, p10, p11));
	arm64_insn_emit(seq, simd_3(SIMD_ADDP, true, 2, p00, p00, p10));
	arm64_insn_emit(seq, simd_3(SIMD_ADD, true, 2, rd, rd, p00));
	arm64_insn_restore(seq);
	return true;
}

static bool mmla_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;

	bool u = arm64_insn_bits(insn, 29, 1);
	bool mixed = arm64_insn_bits(insn, 11, 1);
	bool n_signed = !u && !mixed, m_signed = !u;
	unsigned rd = arm64_insn_rt(insn);
	__uint128_t d = vread(state, rd), n = vread(state, arm64_insn_rn(insn));
	__uint128_t m = vread(state, arm64_insn_bits(insn, 16, 5)), result = 0;

	for (unsigned i = 0; i < 2; i++)
	{
		for (unsigned j = 0; j < 2; j++)
		{
			uint32_t sum = (uint32_t) lane_get(d, 32, 2 * i + j, false);
			for (unsigned k = 0; k < 8; k++)
				sum += (uint32_t) (lane_get(n, 8, 8 * i + k, n_signed) * lane_get(m, 8, 8 * j + k, m_signed));
			result |= lane_put(32, 2 * i + j, sum);
		}
	}
	vwrite(state, rd, result);
	state->regs->pc += 4;
	return true;
}

// ---- the table -------------------------------------------------------------------------------------------------

#define VEC_MASK 0xbfe0fc00u     // vector: Q, Rm, Rn, Rd free
#define SCALAR_MASK 0xffe0fc00u  // scalar (and MMLA, which is Q=1 only): Rm, Rn, Rd free
#define ELEM_MASK 0xbfc0f400u    // by element: Q, L, M, Rm, H, Rn, Rd free
#define ELEM_SCALAR_MASK 0xffc0f400u

#define RDM_REPLACE rdm_replace
#define DOT_REPLACE dot_replace
#define MMLA_REPLACE mmla_replace

const struct arm64_insn_entry arm64_insn_table_simd[] = {
	{ VEC_MASK, 0x2e408400u, "SQRDMLAH (vector, H)", "FEAT_RDM", RDM_REPLACE, rdm_emulate },
	{ VEC_MASK, 0x2e808400u, "SQRDMLAH (vector, S)", "FEAT_RDM", RDM_REPLACE, rdm_emulate },
	{ VEC_MASK, 0x2e408c00u, "SQRDMLSH (vector, H)", "FEAT_RDM", RDM_REPLACE, rdm_emulate },
	{ VEC_MASK, 0x2e808c00u, "SQRDMLSH (vector, S)", "FEAT_RDM", RDM_REPLACE, rdm_emulate },
	{ SCALAR_MASK, 0x7e408400u, "SQRDMLAH (scalar, H)", "FEAT_RDM", RDM_REPLACE, rdm_emulate },
	{ SCALAR_MASK, 0x7e808400u, "SQRDMLAH (scalar, S)", "FEAT_RDM", RDM_REPLACE, rdm_emulate },
	{ SCALAR_MASK, 0x7e408c00u, "SQRDMLSH (scalar, H)", "FEAT_RDM", RDM_REPLACE, rdm_emulate },
	{ SCALAR_MASK, 0x7e808c00u, "SQRDMLSH (scalar, S)", "FEAT_RDM", RDM_REPLACE, rdm_emulate },
	{ ELEM_MASK, 0x2f40d000u, "SQRDMLAH (element, H)", "FEAT_RDM", RDM_REPLACE, rdm_emulate },
	{ ELEM_MASK, 0x2f80d000u, "SQRDMLAH (element, S)", "FEAT_RDM", RDM_REPLACE, rdm_emulate },
	{ ELEM_MASK, 0x2f40f000u, "SQRDMLSH (element, H)", "FEAT_RDM", RDM_REPLACE, rdm_emulate },
	{ ELEM_MASK, 0x2f80f000u, "SQRDMLSH (element, S)", "FEAT_RDM", RDM_REPLACE, rdm_emulate },
	{ ELEM_SCALAR_MASK, 0x7f40d000u, "SQRDMLAH (element, scalar H)", "FEAT_RDM", RDM_REPLACE, rdm_emulate },
	{ ELEM_SCALAR_MASK, 0x7f80d000u, "SQRDMLAH (element, scalar S)", "FEAT_RDM", RDM_REPLACE, rdm_emulate },
	{ ELEM_SCALAR_MASK, 0x7f40f000u, "SQRDMLSH (element, scalar H)", "FEAT_RDM", RDM_REPLACE, rdm_emulate },
	{ ELEM_SCALAR_MASK, 0x7f80f000u, "SQRDMLSH (element, scalar S)", "FEAT_RDM", RDM_REPLACE, rdm_emulate },

	{ VEC_MASK, 0x0e809400u, "SDOT (vector)", "FEAT_DotProd", DOT_REPLACE, dot_emulate },
	{ VEC_MASK, 0x2e809400u, "UDOT (vector)", "FEAT_DotProd", DOT_REPLACE, dot_emulate },
	{ ELEM_MASK, 0x0f80e000u, "SDOT (element)", "FEAT_DotProd", DOT_REPLACE, dot_emulate },
	{ ELEM_MASK, 0x2f80e000u, "UDOT (element)", "FEAT_DotProd", DOT_REPLACE, dot_emulate },

	{ VEC_MASK, 0x0e809c00u, "USDOT (vector)", "FEAT_I8MM", DOT_REPLACE, dot_emulate },
	{ ELEM_MASK, 0x0f80f000u, "USDOT (element)", "FEAT_I8MM", DOT_REPLACE, dot_emulate },
	{ ELEM_MASK, 0x0f00f000u, "SUDOT (element)", "FEAT_I8MM", DOT_REPLACE, dot_emulate },
	{ SCALAR_MASK, 0x4e80a400u, "SMMLA", "FEAT_I8MM", MMLA_REPLACE, mmla_emulate },
	{ SCALAR_MASK, 0x6e80a400u, "UMMLA", "FEAT_I8MM", MMLA_REPLACE, mmla_emulate },
	{ SCALAR_MASK, 0x4e80ac00u, "USMMLA", "FEAT_I8MM", MMLA_REPLACE, mmla_emulate },
};

const unsigned arm64_insn_table_simd_count = sizeof(arm64_insn_table_simd) / sizeof(arm64_insn_table_simd[0]);

#endif // arm64
