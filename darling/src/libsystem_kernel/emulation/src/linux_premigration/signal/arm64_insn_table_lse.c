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

// FEAT_LSE (see arm64_insn_table.c for how to add an instruction): CAS*, CASP*, SWP* and LD<op>* (the ST<op>*
// aliases are LD<op>* with Rt 31).
//
// Every replacement is an exclusive-access retry loop in a stub: the A forms load with LDAXR/LDAXP, the L forms
// store with STLXR/STLXP, the AL forms do both. Between the exclusive load and store there are only register
// instructions and branches within the loop; every scratch register (and NZCV, where the loop compares) is saved
// before the loop and restored after it. The STXR status register is always a scratch register, so it differs
// from the data registers and the base. A base of SP is first copied into a scratch register, since the save
// moved SP.
//
// The emulations use the compiler's __atomic builtins, which the Armv8.0 baseline implements with exclusive loops.

#include <darling/emulation/linux_premigration/signal/arm64_insn_emu.h>

#if defined(__aarch64__) || defined(__arm64__)

#define REG_BIT(r) ((r) == ARM64_REG_SP_OR_ZR ? 0u : 1u << (r))

// ---- encoders --------------------------------------------------------------------------------------------------
// sf: 64-bit operation (X registers) when true, 32-bit (W registers) when false. size: log2 of the access size.

// LDXR/LDAXR{B,H} Wt / Xt, [Xn|SP]
static uint32_t enc_ldxr(unsigned size, bool acquire, unsigned rt, unsigned rn)
{
	return (acquire ? 0x085ffc00u : 0x085f7c00u) | (size << 30) | (rn << 5) | rt;
}

// STXR/STLXR{B,H} Ws, Wt / Xt, [Xn|SP]
static uint32_t enc_stxr(unsigned size, bool release, unsigned rs, unsigned rt, unsigned rn)
{
	return (release ? 0x0800fc00u : 0x08007c00u) | (size << 30) | (rs << 16) | (rn << 5) | rt;
}

// LDXP/LDAXP Wt, Wt2 / Xt, Xt2, [Xn|SP]
static uint32_t enc_ldxp(bool sf, bool acquire, unsigned rt, unsigned rt2, unsigned rn)
{
	return 0x887f0000u | ((uint32_t) sf << 30) | ((uint32_t) acquire << 15) | (rt2 << 10) | (rn << 5) | rt;
}

// STXP/STLXP Ws, Wt, Wt2 / Ws, Xt, Xt2, [Xn|SP]
static uint32_t enc_stxp(bool sf, bool release, unsigned rs, unsigned rt, unsigned rt2, unsigned rn)
{
	return 0x88200000u | ((uint32_t) sf << 30) | (rs << 16) | ((uint32_t) release << 15) | (rt2 << 10) | (rn << 5)
		| rt;
}

// data processing (shifted register, shift 0): Rd = Rn op Rm (31 is the zero register in all three)
#define OP_AND 0x0a000000u
#define OP_BIC 0x0a200000u
#define OP_ORR 0x2a000000u
#define OP_EOR 0x4a000000u
#define OP_ADD 0x0b000000u
#define OP_SUB 0x4b000000u
#define OP_SUBS 0x6b000000u

static uint32_t enc_op(uint32_t op, bool sf, unsigned rd, unsigned rn, unsigned rm)
{
	return op | ((uint32_t) sf << 31) | (rm << 16) | (rn << 5) | rd;
}

// MOV Wd, Wm / Xd, Xm (ORR with the zero register; the W form zeroes the upper half)
static uint32_t enc_mov(bool sf, unsigned rd, unsigned rm)
{
	return enc_op(OP_ORR, sf, rd, ARM64_REG_SP_OR_ZR, rm);
}

// extended register operand of SUB/SUBS (32-bit): UXTB 0, UXTH 1, SXTB 4, SXTH 5
#define EXT_UXTB 0u
#define EXT_SXTB 4u

// SUB Wd, Wn, Wm, <extend> (here Rd and Rn 31 would be WSP: only scratch registers are used for them)
static uint32_t enc_sub_ext(unsigned rd, unsigned rn, unsigned rm, unsigned option)
{
	return 0x4b200000u | (rm << 16) | (option << 13) | (rn << 5) | rd;
}

// CMP Wn, Wm, <extend> (SUBS WZR, Wn, Wm, <extend>; Rn 31 would be WSP)
static uint32_t enc_cmp_ext(unsigned rn, unsigned rm, unsigned option)
{
	return 0x6b200000u | (rm << 16) | (option << 13) | (rn << 5) | ARM64_REG_SP_OR_ZR;
}

#define COND_HI 8u
#define COND_LO 3u
#define COND_GT 12u
#define COND_LT 11u

// CSEL Rd, Rn, Rm, cond
static uint32_t enc_csel(bool sf, unsigned rd, unsigned rn, unsigned rm, unsigned cond)
{
	return 0x1a800000u | ((uint32_t) sf << 31) | (rm << 16) | (cond << 12) | (rn << 5) | rd;
}

#define ENC_CLREX 0xd5033f5fu

// CBNZ at index from to index to of the sequence
static void emit_cbnz_to(struct arm64_insn_seq* seq, unsigned rt, unsigned to)
{
	arm64_insn_emit(seq, arm64_enc_cbz(true, rt, (int32_t) to - (int32_t) seq->count));
}

// ---- building the loops ----------------------------------------------------------------------------------------

// A scratch register outside avoid: x9-x17 first, then the others (never x18, the platform register). All of them
// are saved before use, so any will do; the loops of CASP need more than x9-x17 can give when the operands are
// among them.
static unsigned pick_scratch(uint32_t* avoid)
{
	static const uint8_t order[] = {
		17, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0,
		19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30,
	};
	for (unsigned i = 0; i < sizeof(order); i++)
	{
		unsigned r = order[i];
		if (!(*avoid & (1u << r)))
		{
			*avoid |= 1u << r;
			return r;
		}
	}
	return 0; // unreachable: at most 5 operand and 5 scratch registers
}

// The fields shared by all FEAT_LSE atomics.
struct lse_insn
{
	unsigned size; // log2 of the access size (CASP: of one register)
	bool acquire, release;
	unsigned rs, rt, rn;
};

// SWP/LD<op>: size 111000 A R 1 Rs o3 opc 00 Rn Rt
static struct lse_insn decode_atomic(uint32_t insn)
{
	struct lse_insn d = {
		.size = arm64_insn_bits(insn, 30, 2),
		.acquire = arm64_insn_bits(insn, 23, 1),
		.release = arm64_insn_bits(insn, 22, 1),
		.rs = arm64_insn_bits(insn, 16, 5),
		.rt = arm64_insn_rt(insn),
		.rn = arm64_insn_rn(insn),
	};
	return d;
}

// CAS: size 001000 1 L 1 Rs o0 11111 Rn Rt; CASP: 0 sz 001000 0 L 1 Rs o0 11111 Rn Rt. L is acquire, o0 release.
static struct lse_insn decode_cas(uint32_t insn, bool pair)
{
	struct lse_insn d = {
		.size = pair ? 2 + arm64_insn_bits(insn, 30, 1) : arm64_insn_bits(insn, 30, 2),
		.acquire = arm64_insn_bits(insn, 22, 1),
		.release = arm64_insn_bits(insn, 15, 1),
		.rs = arm64_insn_bits(insn, 16, 5),
		.rt = arm64_insn_rt(insn),
		.rn = arm64_insn_rn(insn),
	};
	return d;
}

// Saves the scratch registers of mask (and NZCV if nzcv), and returns the register to use as the base.
static unsigned begin_loop(struct arm64_insn_seq* seq, const struct lse_insn* d, uint32_t* avoid, uint32_t mask,
		bool nzcv)
{
	unsigned base = d->rn;
	if (d->rn == ARM64_REG_SP_OR_ZR)
	{
		base = pick_scratch(avoid);
		mask |= 1u << base;
	}
	arm64_insn_save(seq, mask, nzcv);
	if (d->rn == ARM64_REG_SP_OR_ZR)
		arm64_insn_emit_address(seq, base, ARM64_REG_SP_OR_ZR, 0);
	return base;
}

// SWP*, LD<op>* (o3 opc): Rt = [Xn], [Xn] = [Xn] op Rs, atomically.
//
//     loop: LD{A}XR  a, [base]
//           <op>     b, a, s           (SWP: none, the store takes s)
//           ST{L}XR  c, b, [base]
//           CBNZ     c, loop
//           MOV      t, a              (unless Rt is 31)
//
// The min/max ops compare (CMP and CSEL), so NZCV is saved around them. Signed B/H: a is zero-extended, so
// SXTB/SXTH b, a; CMP b, s, SXTB/SXTH; CSEL b, b, s. Unsigned B/H: CMP a, s, UXTB/UXTH; CSEL b, a, s. The store
// takes the low bits of b.
static bool atomic_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	struct lse_insn d = decode_atomic(insn);
	unsigned op = arm64_insn_bits(insn, 12, 4); // o3 opc
	bool sf = d.size == 3;
	bool compares = op >= 4 && op < 8;
	uint32_t avoid = REG_BIT(d.rs) | REG_BIT(d.rt) | REG_BIT(d.rn) | (1u << 18);
	unsigned a = pick_scratch(&avoid);
	unsigned b = pick_scratch(&avoid);
	unsigned c = pick_scratch(&avoid);
	unsigned base = begin_loop(seq, &d, &avoid, (1u << a) | (1u << b) | (1u << c), compares);
	unsigned data = b;

	unsigned loop = seq->count;
	arm64_insn_emit(seq, enc_ldxr(d.size, d.acquire, a, base));
	switch (op)
	{
		case 0: arm64_insn_emit(seq, enc_op(OP_ADD, sf, b, a, d.rs)); break; // LDADD
		case 1: arm64_insn_emit(seq, enc_op(OP_BIC, sf, b, a, d.rs)); break; // LDCLR
		case 2: arm64_insn_emit(seq, enc_op(OP_EOR, sf, b, a, d.rs)); break; // LDEOR
		case 3: arm64_insn_emit(seq, enc_op(OP_ORR, sf, b, a, d.rs)); break; // LDSET
		case 4: // LDSMAX
		case 5: // LDSMIN
		{
			unsigned cond = op == 4 ? COND_GT : COND_LT;
			if (d.size < 2)
			{
				arm64_insn_emit(seq, arm64_enc_sxt(d.size, false, b, a));
				arm64_insn_emit(seq, enc_cmp_ext(b, d.rs, EXT_SXTB + d.size));
				arm64_insn_emit(seq, enc_csel(false, b, b, d.rs, cond));
			}
			else
			{
				arm64_insn_emit(seq, enc_op(OP_SUBS, sf, ARM64_REG_SP_OR_ZR, a, d.rs));
				arm64_insn_emit(seq, enc_csel(sf, b, a, d.rs, cond));
			}
			break;
		}
		case 6: // LDUMAX
		case 7: // LDUMIN
		{
			unsigned cond = op == 6 ? COND_HI : COND_LO;
			if (d.size < 2)
				arm64_insn_emit(seq, enc_cmp_ext(a, d.rs, EXT_UXTB + d.size));
			else
				arm64_insn_emit(seq, enc_op(OP_SUBS, sf, ARM64_REG_SP_OR_ZR, a, d.rs));
			arm64_insn_emit(seq, enc_csel(sf, b, a, d.rs, cond));
			break;
		}
		case 8: // SWP
			data = d.rs;
			break;
		default:
			return false;
	}
	arm64_insn_emit(seq, enc_stxr(d.size, d.release, c, data, base));
	emit_cbnz_to(seq, c, loop);
	if (d.rt != ARM64_REG_SP_OR_ZR)
		arm64_insn_emit(seq, enc_mov(sf, d.rt, a));
	arm64_insn_restore(seq);
	return true;
}

// CAS*: compares [Xn] with Rs (B/H: its zero-extended low bits), stores Rt if they are equal; Rs = the old value
// in either case.
//
//     loop: LD{A}XR  a, [base]
//           SUB      c, a, s           (B/H: SUB c, a, s, UXTB/UXTH; no flags are set)
//           CBNZ     c, fail
//           ST{L}XR  c, t, [base]
//           CBNZ     c, loop
//     fail: CLREX                      (after a successful store too: harmless)
//           MOV      s, a              (unless Rs is 31)
static bool cas_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	struct lse_insn d = decode_cas(insn, false);
	bool sf = d.size == 3;
	uint32_t avoid = REG_BIT(d.rs) | REG_BIT(d.rt) | REG_BIT(d.rn) | (1u << 18);
	unsigned a = pick_scratch(&avoid);
	unsigned c = pick_scratch(&avoid);
	unsigned base = begin_loop(seq, &d, &avoid, (1u << a) | (1u << c), false);

	unsigned loop = seq->count;
	arm64_insn_emit(seq, enc_ldxr(d.size, d.acquire, a, base));
	if (d.size < 2)
		arm64_insn_emit(seq, enc_sub_ext(c, a, d.rs, EXT_UXTB + d.size));
	else
		arm64_insn_emit(seq, enc_op(OP_SUB, sf, c, a, d.rs));
	unsigned branch = seq->count;
	arm64_insn_emit(seq, 0); // CBNZ c, fail
	arm64_insn_emit(seq, enc_stxr(d.size, d.release, c, d.rt, base));
	emit_cbnz_to(seq, c, loop);
	if (!seq->overflow)
		seq->insn[branch] = arm64_enc_cbz(true, c, (int32_t) (seq->count - branch));
	arm64_insn_emit(seq, ENC_CLREX);
	if (d.rs != ARM64_REG_SP_OR_ZR)
		arm64_insn_emit(seq, enc_mov(sf, d.rs, a));
	arm64_insn_restore(seq);
	return true;
}

// CASP*: the same with register pairs (Rs, Rs+1) and (Rt, Rt+1), both even, the first at the lower address.
//
//     loop: LD{A}XP  a, a2, [base]
//           EOR      c, a, s
//           EOR      b, a2, s+1
//           ORR      c, c, b
//           CBNZ     c, fail
//           ST{L}XP  c, t, t+1, [base]
//           CBNZ     c, loop
//           B        done
//     fail: STXP     c, a, a2, [base]  (64-bit: see below; 32-bit: CLREX)
//           CBNZ     c, loop
//     done: MOV      s, a
//           MOV      s+1, a2           (unless Rs+1 is 31)
//
// An LDXP of two doublewords is single-copy atomic only when the STXP that pairs with it succeeds, so when the
// compare fails the 64-bit form writes the pair it read back, and starts over if that store fails: the old value
// it returns was then read atomically (this is what compilers do for a 128-bit compare-and-swap on Armv8.0). The
// write stores the value memory already holds. A pair of words is a single-copy atomic doubleword, so the 32-bit
// form only clears the monitor.
static bool casp_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	struct lse_insn d = decode_cas(insn, true);
	bool sf = d.size == 3;
	unsigned s2 = d.rs + 1, t2 = d.rt + 1;

	if ((d.rs & 1) || (d.rt & 1))
		return false;
	uint32_t avoid = REG_BIT(d.rs) | REG_BIT(s2) | REG_BIT(d.rt) | REG_BIT(t2) | REG_BIT(d.rn) | (1u << 18);
	unsigned a = pick_scratch(&avoid);
	unsigned a2 = pick_scratch(&avoid);
	unsigned b = pick_scratch(&avoid);
	unsigned c = pick_scratch(&avoid);
	unsigned base = begin_loop(seq, &d, &avoid, (1u << a) | (1u << a2) | (1u << b) | (1u << c), false);

	unsigned loop = seq->count;
	arm64_insn_emit(seq, enc_ldxp(sf, d.acquire, a, a2, base));
	arm64_insn_emit(seq, enc_op(OP_EOR, sf, c, a, d.rs));
	arm64_insn_emit(seq, enc_op(OP_EOR, sf, b, a2, s2));
	arm64_insn_emit(seq, enc_op(OP_ORR, sf, c, c, b));
	unsigned branch = seq->count;
	arm64_insn_emit(seq, 0); // CBNZ c, fail
	arm64_insn_emit(seq, enc_stxp(sf, d.release, c, d.rt, t2, base));
	emit_cbnz_to(seq, c, loop);
	if (sf)
	{
		arm64_insn_emit(seq, arm64_enc_b(3));
		if (!seq->overflow)
			seq->insn[branch] = arm64_enc_cbz(true, c, (int32_t) (seq->count - branch));
		arm64_insn_emit(seq, enc_stxp(true, false, c, a, a2, base));
		emit_cbnz_to(seq, c, loop);
	}
	else
	{
		if (!seq->overflow)
			seq->insn[branch] = arm64_enc_cbz(true, c, (int32_t) (seq->count - branch));
		arm64_insn_emit(seq, ENC_CLREX);
	}
	arm64_insn_emit(seq, enc_mov(sf, d.rs, a));
	if (s2 != ARM64_REG_SP_OR_ZR)
		arm64_insn_emit(seq, enc_mov(sf, s2, a2));
	arm64_insn_restore(seq);
	return true;
}

// ---- emulations ------------------------------------------------------------------------------------------------

// The memory orders of an access with acquire and/or release semantics, for success and for failure (a failed
// compare-and-swap only loads).
static int order_of(bool acquire, bool release)
{
	if (acquire && release)
		return __ATOMIC_ACQ_REL;
	if (acquire)
		return __ATOMIC_ACQUIRE;
	if (release)
		return __ATOMIC_RELEASE;
	return __ATOMIC_RELAXED;
}

static int failure_order_of(bool acquire)
{
	return acquire ? __ATOMIC_ACQUIRE : __ATOMIC_RELAXED;
}

static int64_t sign_extend(uint64_t value, unsigned size)
{
	unsigned shift = 64 - (8u << size);
	return (int64_t) (value << shift) >> shift;
}

// The new memory value of LD<op>/SWP (o3 opc) from the old one; only the low 8 << size bits matter.
static uint64_t atomic_new_value(unsigned op, unsigned size, uint64_t old, uint64_t operand)
{
	uint64_t mask = size == 3 ? ~0ull : (1ull << (8u << size)) - 1;
	switch (op)
	{
		case 0: return old + operand;
		case 1: return old & ~operand;
		case 2: return old ^ operand;
		case 3: return old | operand;
		case 4: return sign_extend(old, size) > sign_extend(operand, size) ? old : operand;
		case 5: return sign_extend(old, size) < sign_extend(operand, size) ? old : operand;
		case 6: return (old & mask) > (operand & mask) ? old : operand;
		case 7: return (old & mask) < (operand & mask) ? old : operand;
		default: return operand; // SWP
	}
}

#define RMW_LOOP(type) \
	do \
	{ \
		volatile type* p = (volatile type*) address; \
		type old = __atomic_load_n(p, __ATOMIC_RELAXED); \
		type desired; \
		do \
			desired = (type) atomic_new_value(op, size, old, operand); \
		while (!__atomic_compare_exchange_n(p, &old, desired, true, order, failure_order)); \
		return old; \
	} \
	while (0)

// Performs LD<op>/SWP on memory and returns the old value, zero-extended.
static uint64_t atomic_rmw(uint64_t address, unsigned size, unsigned op, uint64_t operand, int order,
		int failure_order)
{
	switch (size)
	{
		case 0: RMW_LOOP(uint8_t);
		case 1: RMW_LOOP(uint16_t);
		case 2: RMW_LOOP(uint32_t);
		default: RMW_LOOP(uint64_t);
	}
}

#undef RMW_LOOP

static bool atomic_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct lse_insn d = decode_atomic(insn);
	unsigned op = arm64_insn_bits(insn, 12, 4);
	uint64_t address = arm64_insn_base(state, d.rn);
	uint64_t operand = arm64_insn_xreg(state, d.rs);

	if (op > 8)
		return false;
	uint64_t old = atomic_rmw(address, d.size, op, operand, order_of(d.acquire, d.release),
			failure_order_of(d.acquire));
	arm64_insn_set_xreg(state, d.rt, old);
	state->regs->pc += 4;
	return true;
}

#define CAS_ONCE(type) \
	do \
	{ \
		type expected = (type) compare; \
		__atomic_compare_exchange_n((volatile type*) address, &expected, (type) desired, false, order, \
				failure_order); \
		return expected; \
	} \
	while (0)

// Compare-and-swap of 1 << size bytes; returns the old value, zero-extended.
static uint64_t cas_once(uint64_t address, unsigned size, uint64_t compare, uint64_t desired, int order,
		int failure_order)
{
	switch (size)
	{
		case 0: CAS_ONCE(uint8_t);
		case 1: CAS_ONCE(uint16_t);
		case 2: CAS_ONCE(uint32_t);
		default: CAS_ONCE(uint64_t);
	}
}

#undef CAS_ONCE

static bool cas_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct lse_insn d = decode_cas(insn, false);
	uint64_t address = arm64_insn_base(state, d.rn);
	uint64_t compare = arm64_insn_xreg(state, d.rs);
	uint64_t desired = arm64_insn_xreg(state, d.rt);

	uint64_t old = cas_once(address, d.size, compare, desired, order_of(d.acquire, d.release),
			failure_order_of(d.acquire));
	arm64_insn_set_xreg(state, d.rs, old);
	state->regs->pc += 4;
	return true;
}

static bool casp_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct lse_insn d = decode_cas(insn, true);
	uint64_t address = arm64_insn_base(state, d.rn);
	uint64_t s0 = arm64_insn_xreg(state, d.rs), s1 = arm64_insn_xreg(state, d.rs + 1);
	uint64_t t0 = arm64_insn_xreg(state, d.rt), t1 = arm64_insn_xreg(state, d.rt + 1);
	int order = order_of(d.acquire, d.release);
	int failure_order = failure_order_of(d.acquire);

	if ((d.rs & 1) || (d.rt & 1))
		return false;

	if (d.size == 2)
	{
		// the first register at the lower address
		uint64_t expected = (uint32_t) s0 | (s1 << 32);
		uint64_t desired = (uint32_t) t0 | (t1 << 32);
		__atomic_compare_exchange_n((volatile uint64_t*) address, &expected, desired, false, order, failure_order);
		s0 = (uint32_t) expected;
		s1 = expected >> 32;
	}
	else
	{
		unsigned __int128 expected = s0 | ((unsigned __int128) s1 << 64);
		unsigned __int128 desired = t0 | ((unsigned __int128) t1 << 64);
		__atomic_compare_exchange_n((volatile unsigned __int128*) address, &expected, desired, false, order,
				failure_order);
		s0 = (uint64_t) expected;
		s1 = (uint64_t) (expected >> 64);
	}

	arm64_insn_set_xreg(state, d.rs, s0);
	arm64_insn_set_xreg(state, d.rs + 1, s1);
	state->regs->pc += 4;
	return true;
}

// ---- the table -------------------------------------------------------------------------------------------------

// SWP/LD<op>: size, A, R, o3 and opc fixed; Rs, Rn and Rt free.
#define ATOMIC_MASK 0xffe0fc00u
#define ATOMIC_A (1u << 23)
#define ATOMIC_R (1u << 22)

#define ATOMIC_SIZES(name, bits) \
	{ ATOMIC_MASK, 0x38200000u | (bits), name "B", "FEAT_LSE", atomic_replace, atomic_emulate }, \
	{ ATOMIC_MASK, 0x78200000u | (bits), name "H", "FEAT_LSE", atomic_replace, atomic_emulate }, \
	{ ATOMIC_MASK, 0xb8200000u | (bits), name " (32-bit)", "FEAT_LSE", atomic_replace, atomic_emulate }, \
	{ ATOMIC_MASK, 0xf8200000u | (bits), name " (64-bit)", "FEAT_LSE", atomic_replace, atomic_emulate }

// o3 opc in bits 15-12
#define ATOMIC_OP(name, op) \
	ATOMIC_SIZES(name, (op) << 12), \
	ATOMIC_SIZES(name "A", ((op) << 12) | ATOMIC_A), \
	ATOMIC_SIZES(name "L", ((op) << 12) | ATOMIC_R), \
	ATOMIC_SIZES(name "AL", ((op) << 12) | ATOMIC_A | ATOMIC_R)

// CAS: size, L, o0 and Rt2 (11111) fixed.
#define CAS_MASK 0xffe0fc00u
#define CAS_L (1u << 22)
#define CAS_O0 (1u << 15)

#define CAS_SIZES(name, bits) \
	{ CAS_MASK, 0x08a07c00u | (bits), name "B", "FEAT_LSE", cas_replace, cas_emulate }, \
	{ CAS_MASK, 0x48a07c00u | (bits), name "H", "FEAT_LSE", cas_replace, cas_emulate }, \
	{ CAS_MASK, 0x88a07c00u | (bits), name " (32-bit)", "FEAT_LSE", cas_replace, cas_emulate }, \
	{ CAS_MASK, 0xc8a07c00u | (bits), name " (64-bit)", "FEAT_LSE", cas_replace, cas_emulate }

// CASP: sz, L, o0 and Rt2 fixed, and the low bits of Rs and Rt (0: odd registers are no pair).
#define CASP_MASK 0xffe1fc01u

#define CASP_SIZES(name, bits) \
	{ CASP_MASK, 0x08207c00u | (bits), name " (32-bit)", "FEAT_LSE", casp_replace, casp_emulate }, \
	{ CASP_MASK, 0x48207c00u | (bits), name " (64-bit)", "FEAT_LSE", casp_replace, casp_emulate }

const struct arm64_insn_entry arm64_insn_table_lse[] = {
	CAS_SIZES("CAS", 0),
	CAS_SIZES("CASA", CAS_L),
	CAS_SIZES("CASL", CAS_O0),
	CAS_SIZES("CASAL", CAS_L | CAS_O0),

	CASP_SIZES("CASP", 0),
	CASP_SIZES("CASPA", CAS_L),
	CASP_SIZES("CASPL", CAS_O0),
	CASP_SIZES("CASPAL", CAS_L | CAS_O0),

	ATOMIC_OP("SWP", 8),
	ATOMIC_OP("LDADD", 0),
	ATOMIC_OP("LDCLR", 1),
	ATOMIC_OP("LDEOR", 2),
	ATOMIC_OP("LDSET", 3),
	ATOMIC_OP("LDSMAX", 4),
	ATOMIC_OP("LDSMIN", 5),
	ATOMIC_OP("LDUMAX", 6),
	ATOMIC_OP("LDUMIN", 7),
};

const unsigned arm64_insn_table_lse_count = sizeof(arm64_insn_table_lse) / sizeof(arm64_insn_table_lse[0]);

#endif // arm64
