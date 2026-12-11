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

// FEAT_JSCVT, FEAT_FRINTTS, FEAT_FCMA, FEAT_FHM and FEAT_BF16 (see arm64_insn_table.c for how to add an instruction).
//
// None of these has a short exact Armv8.0 equivalent, so every entry is emulate-only. The emulations follow the
// pseudocode of the Arm ARM (DDI 0487):
//
// - single- and double-precision arithmetic (FCMLA, FCADD, FMLAL*, BFMLAL*) runs on the host's FMADD and FADD
//   under the thread's FPCR (arm64_insn_fp_begin/end), which round, flush and raise flags as the instruction would;
// - everything else (half-precision arithmetic, FRINT32/64*, FJCVTZS, the BFloat16 conversions, BFDOT and BFMMLA)
//   is done with integers by the small software floating-point code below, which reads the FPCR and sets the FPSR
//   flags itself.

#include <darling/emulation/linux_premigration/signal/arm64_insn_emu.h>

#if defined(__aarch64__) || defined(__arm64__)

// ---- FPCR and FPSR ---------------------------------------------------------------------------------------------

#define FPCR_FZ16 (1u << 19)
#define FPCR_RMODE_SHIFT 22
#define FPCR_FZ (1u << 24)
#define FPCR_DN (1u << 25)

#define FPSR_IOC (1u << 0)
#define FPSR_OFC (1u << 2)
#define FPSR_UFC (1u << 3)
#define FPSR_IXC (1u << 4)
#define FPSR_IDC (1u << 7)

// rounding modes: FPCR.RMode, and round to odd
enum
{
	RN = 0, // to nearest, ties to even
	RP = 1, // towards +infinity
	RM = 2, // towards -infinity
	RZ = 3, // towards zero
	RO = 4, // to odd
};

static unsigned fpcr_rmode(uint32_t fpcr)
{
	return (fpcr >> FPCR_RMODE_SHIFT) & 3;
}

// ---- vector registers ------------------------------------------------------------------------------------------

// A copy of a whole vector register (two little-endian doublewords), and lane access (lanes of 1 << size bytes).
struct vec
{
	uint64_t d[2];
};

static struct vec vec_read(struct arm64_insn_state* state, unsigned n)
{
	struct vec v;
	__builtin_memcpy(&v, arm64_insn_vreg(state, n), 16);
	return v;
}

// Writes a result; 64-bit results (q false) clear the upper half of the register.
static void vec_write(struct arm64_insn_state* state, unsigned n, struct vec v, bool q)
{
	if (!q)
		v.d[1] = 0;
	__builtin_memcpy(arm64_insn_vreg(state, n), &v, 16);
}

static uint64_t lane(const struct vec* v, unsigned size, unsigned i)
{
	unsigned bits = 8u << size;
	unsigned per = 64 / bits;
	uint64_t word = v->d[i / per];
	return bits == 64 ? word : (word >> (bits * (i % per))) & ((1ull << bits) - 1);
}

static void set_lane(struct vec* v, unsigned size, unsigned i, uint64_t value)
{
	unsigned bits = 8u << size;
	unsigned per = 64 / bits;
	uint64_t* word = &v->d[i / per];
	if (bits == 64)
	{
		*word = value;
		return;
	}
	unsigned shift = bits * (i % per);
	uint64_t mask = ((1ull << bits) - 1) << shift;
	*word = (*word & ~mask) | ((value << shift) & mask);
}

static unsigned insn_rd(uint32_t insn) { return arm64_insn_bits(insn, 0, 5); }
static unsigned insn_rn(uint32_t insn) { return arm64_insn_bits(insn, 5, 5); }
static unsigned insn_rm(uint32_t insn) { return arm64_insn_bits(insn, 16, 5); }
static bool insn_q(uint32_t insn) { return arm64_insn_bits(insn, 30, 1); }

// ---- software floating point -----------------------------------------------------------------------------------
// Formats are given by their numbers of exponent and fraction bits: half 5/10, BFloat16 8/7, single 8/23,
// double 11/52.

#define H_FMT 5, 10
#define BF_FMT 8, 7
#define S_FMT 8, 23
#define D_FMT 11, 52

enum fp_class
{
	FP_ZERO,
	FP_NUMBER, // normal or denormal: (-1)^sign * mant * 2^exp
	FP_INF,
	FP_QNAN,
	FP_SNAN,
};

struct fp
{
	enum fp_class cls;
	bool sign;
	uint64_t mant;
	int exp;
};

static uint64_t fp_sign_bit(unsigned ebits, unsigned fbits)
{
	return 1ull << (ebits + fbits);
}

static uint64_t fp_inf(bool sign, unsigned ebits, unsigned fbits)
{
	return (sign ? fp_sign_bit(ebits, fbits) : 0) | ((((1ull << ebits) - 1)) << fbits);
}

static uint64_t fp_default_nan(unsigned ebits, unsigned fbits)
{
	return fp_inf(false, ebits, fbits) | (1ull << (fbits - 1));
}

static int fp_bias(unsigned ebits)
{
	return (1 << (ebits - 1)) - 1;
}

// FPUnpack: flush, when true, turns denormals into zeros (and sets IDC in *idc_flags, unless that is NULL: FZ16
// flushes half-precision inputs without IDC).
static struct fp fp_unpack(uint64_t bits, unsigned ebits, unsigned fbits, bool flush, uint32_t* idc_flags)
{
	struct fp x;
	uint64_t frac = bits & ((1ull << fbits) - 1);
	uint64_t e = (bits >> fbits) & ((1ull << ebits) - 1);
	x.sign = (bits >> (ebits + fbits)) & 1;
	x.mant = 0;
	x.exp = 0;
	if (e == 0)
	{
		if (frac == 0 || flush)
		{
			x.cls = FP_ZERO;
			if (frac != 0 && idc_flags != NULL)
				*idc_flags |= FPSR_IDC;
		}
		else
		{
			x.cls = FP_NUMBER;
			x.mant = frac;
			x.exp = 1 - fp_bias(ebits) - (int) fbits;
		}
	}
	else if (e == (1ull << ebits) - 1)
	{
		if (frac == 0)
			x.cls = FP_INF;
		else
			x.cls = (frac >> (fbits - 1)) & 1 ? FP_QNAN : FP_SNAN;
	}
	else
	{
		x.cls = FP_NUMBER;
		x.mant = frac | (1ull << fbits);
		x.exp = (int) e - fp_bias(ebits) - (int) fbits;
	}
	return x;
}

static bool fp_is_nan(const struct fp* x)
{
	return x->cls == FP_QNAN || x->cls == FP_SNAN;
}

// FPProcessNaN: the NaN bits, quietened (IOC if signalling), or the default NaN with FPCR.DN.
static uint64_t fp_process_nan(uint64_t bits, const struct fp* x, unsigned ebits, unsigned fbits, uint32_t fpcr,
		uint32_t* flags)
{
	if (x->cls == FP_SNAN)
	{
		*flags |= FPSR_IOC;
		bits |= 1ull << (fbits - 1);
	}
	if (fpcr & FPCR_DN)
		bits = fp_default_nan(ebits, fbits);
	return bits;
}

// FPProcessNaNs/FPProcessNaNs3: the first signalling NaN, else the first quiet NaN, of count operands. Returns
// false if there is none.
static bool fp_process_nans(unsigned count, const uint64_t* bits, const struct fp* x, unsigned ebits, unsigned fbits,
		uint32_t fpcr, uint32_t* flags, uint64_t* result)
{
	for (unsigned pass = 0; pass < 2; pass++)
		for (unsigned i = 0; i < count; i++)
			if (x[i].cls == (pass == 0 ? FP_SNAN : FP_QNAN))
			{
				*result = fp_process_nan(bits[i], &x[i], ebits, fbits, fpcr, flags);
				return true;
			}
	return false;
}

static unsigned msb64(uint64_t x)
{
	return 63 - (unsigned) __builtin_clzll(x);
}

// FPRoundBase: rounds (-1)^sign * mant * 2^exp (mant not 0) to the format, in rounding mode rmode. flush: values
// below the minimum normal become zero (with UFC). bf_round: the BFRound of the BFloat16 dot products instead
// (flush without a flag, overflow to infinity, flags not raised; use with RO and flush).
static uint64_t fp_round(bool sign, uint64_t mant, int exp, unsigned ebits, unsigned fbits, unsigned rmode, bool flush,
		bool bf_round, uint32_t* flags)
{
	uint32_t ignored = 0;
	if (bf_round)
		flags = &ignored;
	int e = (int) msb64(mant) + exp; // the value is in [2^e, 2^(e+1))
	int emin = 1 - fp_bias(ebits);
	uint64_t sign_bit = sign ? fp_sign_bit(ebits, fbits) : 0;

	if (flush && e < emin)
	{
		*flags |= FPSR_UFC;
		return sign_bit;
	}

	unsigned biased = e < emin ? 0 : (unsigned) (e - emin + 1);
	int shift = (e < emin ? emin : e) - (int) fbits - exp; // shift right that leaves the units in the last place
	uint64_t int_mant;
	unsigned error; // 0: exact, 1: below half an ulp, 2: half, 3: above half
	if (shift <= 0)
	{
		int_mant = mant << -shift;
		error = 0;
	}
	else if (shift > 64)
	{
		int_mant = 0;
		error = 1;
	}
	else
	{
		uint64_t rem = shift == 64 ? mant : mant & ((1ull << shift) - 1);
		uint64_t half = 1ull << (shift - 1);
		int_mant = shift == 64 ? 0 : mant >> shift;
		error = rem == 0 ? 0 : rem < half ? 1 : rem == half ? 2 : 3;
	}

	if (biased == 0 && error != 0)
		*flags |= FPSR_UFC;

	bool round_up, overflow_to_inf;
	switch (rmode)
	{
		case RN: round_up = error == 3 || (error == 2 && (int_mant & 1)); overflow_to_inf = true; break;
		case RP: round_up = error != 0 && !sign; overflow_to_inf = !sign; break;
		case RM: round_up = error != 0 && sign; overflow_to_inf = sign; break;
		default: round_up = false; overflow_to_inf = false; break;
	}
	if (round_up)
		int_mant++;
	if (rmode == RO && error != 0)
		int_mant |= 1;

	// a normal int_mant has the implicit bit (2^fbits); rounding up to 2^(fbits + 1) carries into the exponent, and
	// a denormal rounding up to 2^fbits becomes the minimum normal
	uint64_t magnitude = biased == 0 ? int_mant : ((uint64_t) (biased - 1) << fbits) + int_mant;
	if ((magnitude >> fbits) >= (1ull << ebits) - 1)
	{
		*flags |= FPSR_OFC | FPSR_IXC;
		if (overflow_to_inf || bf_round)
			return fp_inf(sign, ebits, fbits);
		return fp_inf(sign, ebits, fbits) - 1; // the maximum normal
	}
	if (error != 0)
		*flags |= FPSR_IXC;
	return sign_bit | magnitude;
}

// The exact sum of two numbers (mantissas of at most 60 bits), or false if it is exactly zero. A part of the
// smaller operand that falls off the end is kept as a sticky bit, far below any precision rounded to here.
static bool fp_add_exact(struct fp a, struct fp b, struct fp* sum)
{
	unsigned sh = (unsigned) __builtin_clzll(a.mant) - 2;
	a.mant <<= sh;
	a.exp -= (int) sh;
	sh = (unsigned) __builtin_clzll(b.mant) - 2;
	b.mant <<= sh;
	b.exp -= (int) sh;
	if (a.exp < b.exp || (a.exp == b.exp && a.mant < b.mant))
	{
		struct fp t = a;
		a = b;
		b = t;
	}
	unsigned d = (unsigned) (a.exp - b.exp);
	uint64_t bm;
	if (d == 0)
		bm = b.mant;
	else if (d >= 64)
		bm = 1;
	else
		bm = (b.mant >> d) | ((b.mant & ((1ull << d) - 1)) != 0);
	uint64_t m = a.sign == b.sign ? a.mant + bm : a.mant - bm;
	if (m == 0)
		return false;
	sum->cls = FP_NUMBER;
	sum->sign = a.sign;
	sum->mant = m;
	sum->exp = a.exp;
	return true;
}

// FPMulAdd: addend + op1 * op2, fused, in a format with at most 26 significant bits (half here).
static uint64_t fp_muladd(uint64_t addend, uint64_t op1, uint64_t op2, unsigned ebits, unsigned fbits, bool flush,
		uint32_t fpcr, uint32_t* flags, uint32_t* idc_flags)
{
	uint64_t bits[3] = { addend, op1, op2 };
	struct fp x[3];
	for (unsigned i = 0; i < 3; i++)
		x[i] = fp_unpack(bits[i], ebits, fbits, flush, idc_flags);
	const struct fp *a = &x[0], *p1 = &x[1], *p2 = &x[2];

	bool inf1 = p1->cls == FP_INF, inf2 = p2->cls == FP_INF;
	bool zero1 = p1->cls == FP_ZERO, zero2 = p2->cls == FP_ZERO;
	bool inf_times_zero = (inf1 && zero2) || (zero1 && inf2);
	uint64_t result;
	if (fp_process_nans(3, bits, x, ebits, fbits, fpcr, flags, &result))
	{
		if (a->cls == FP_QNAN && inf_times_zero)
		{
			*flags |= FPSR_IOC;
			result = fp_default_nan(ebits, fbits);
		}
		return result;
	}

	bool sign_p = p1->sign ^ p2->sign;
	bool inf_p = inf1 || inf2, zero_p = zero1 || zero2;
	bool inf_a = a->cls == FP_INF, zero_a = a->cls == FP_ZERO;
	if (inf_times_zero || (inf_a && inf_p && a->sign != sign_p))
	{
		*flags |= FPSR_IOC;
		return fp_default_nan(ebits, fbits);
	}
	if ((inf_a && !a->sign) || (inf_p && !sign_p))
		return fp_inf(false, ebits, fbits);
	if ((inf_a && a->sign) || (inf_p && sign_p))
		return fp_inf(true, ebits, fbits);
	if (zero_a && zero_p && a->sign == sign_p)
		return a->sign ? fp_sign_bit(ebits, fbits) : 0;

	struct fp sum;
	bool nonzero;
	if (zero_p)
	{
		sum = *a;
		nonzero = !zero_a;
	}
	else
	{
		struct fp product = { FP_NUMBER, sign_p, p1->mant * p2->mant, p1->exp + p2->exp };
		if (zero_a)
		{
			sum = product;
			nonzero = true;
		}
		else
		{
			nonzero = fp_add_exact(*a, product, &sum);
		}
	}
	unsigned rmode = fpcr_rmode(fpcr);
	if (!nonzero)
		return rmode == RM ? fp_sign_bit(ebits, fbits) : 0;
	return fp_round(sum.sign, sum.mant, sum.exp, ebits, fbits, rmode, flush, false, flags);
}

// FPAdd: op1 + op2.
static uint64_t fp_add(uint64_t op1, uint64_t op2, unsigned ebits, unsigned fbits, bool flush, uint32_t fpcr,
		uint32_t* flags, uint32_t* idc_flags)
{
	uint64_t bits[2] = { op1, op2 };
	struct fp x[2];
	for (unsigned i = 0; i < 2; i++)
		x[i] = fp_unpack(bits[i], ebits, fbits, flush, idc_flags);
	uint64_t result;
	if (fp_process_nans(2, bits, x, ebits, fbits, fpcr, flags, &result))
		return result;

	bool inf1 = x[0].cls == FP_INF, inf2 = x[1].cls == FP_INF;
	if (inf1 && inf2 && x[0].sign != x[1].sign)
	{
		*flags |= FPSR_IOC;
		return fp_default_nan(ebits, fbits);
	}
	if ((inf1 && !x[0].sign) || (inf2 && !x[1].sign))
		return fp_inf(false, ebits, fbits);
	if ((inf1 && x[0].sign) || (inf2 && x[1].sign))
		return fp_inf(true, ebits, fbits);
	bool zero1 = x[0].cls == FP_ZERO, zero2 = x[1].cls == FP_ZERO;
	if (zero1 && zero2 && x[0].sign == x[1].sign)
		return x[0].sign ? fp_sign_bit(ebits, fbits) : 0;

	struct fp sum;
	bool nonzero = true;
	if (zero1 && zero2)
		nonzero = false;
	else if (zero1)
		sum = x[1];
	else if (zero2)
		sum = x[0];
	else
		nonzero = fp_add_exact(x[0], x[1], &sum);
	unsigned rmode = fpcr_rmode(fpcr);
	if (!nonzero)
		return rmode == RM ? fp_sign_bit(ebits, fbits) : 0;
	return fp_round(sum.sign, sum.mant, sum.exp, ebits, fbits, rmode, flush, false, flags);
}

// ---- host arithmetic -------------------------------------------------------------------------------------------
// Single and double precision run on the host's instructions, between arm64_insn_fp_begin() and _end(). Inline
// assembly fixes the operand order, which decides which NaN propagates: FMADD d, n, m, a is FPMulAdd(a, n, m) and
// FADD d, n, m is FPAdd(n, m).

static uint32_t host_fmadd_s(uint32_t addend, uint32_t op1, uint32_t op2)
{
	float a, n, m, r;
	__builtin_memcpy(&a, &addend, 4);
	__builtin_memcpy(&n, &op1, 4);
	__builtin_memcpy(&m, &op2, 4);
	__asm__ volatile("fmadd %s0, %s1, %s2, %s3" : "=w"(r) : "w"(n), "w"(m), "w"(a));
	uint32_t result;
	__builtin_memcpy(&result, &r, 4);
	return result;
}

static uint64_t host_fmadd_d(uint64_t addend, uint64_t op1, uint64_t op2)
{
	double a, n, m, r;
	__builtin_memcpy(&a, &addend, 8);
	__builtin_memcpy(&n, &op1, 8);
	__builtin_memcpy(&m, &op2, 8);
	__asm__ volatile("fmadd %d0, %d1, %d2, %d3" : "=w"(r) : "w"(n), "w"(m), "w"(a));
	uint64_t result;
	__builtin_memcpy(&result, &r, 8);
	return result;
}

static uint32_t host_fadd_s(uint32_t op1, uint32_t op2)
{
	float n, m, r;
	__builtin_memcpy(&n, &op1, 4);
	__builtin_memcpy(&m, &op2, 4);
	__asm__ volatile("fadd %s0, %s1, %s2" : "=w"(r) : "w"(n), "w"(m));
	uint32_t result;
	__builtin_memcpy(&result, &r, 4);
	return result;
}

static uint64_t host_fadd_d(uint64_t op1, uint64_t op2)
{
	double n, m, r;
	__builtin_memcpy(&n, &op1, 8);
	__builtin_memcpy(&m, &op2, 8);
	__asm__ volatile("fadd %d0, %d1, %d2" : "=w"(r) : "w"(n), "w"(m));
	uint64_t result;
	__builtin_memcpy(&result, &r, 8);
	return result;
}

// FPMulAdd and FPAdd for elements of 1 << size bytes (half: in software, with FPCR.FZ16).
static uint64_t elem_muladd(unsigned size, uint64_t addend, uint64_t op1, uint64_t op2, uint32_t fpcr,
		uint32_t* flags)
{
	switch (size)
	{
		case 1: return fp_muladd(addend, op1, op2, H_FMT, (fpcr & FPCR_FZ16) != 0, fpcr, flags, NULL);
		case 2: return host_fmadd_s((uint32_t) addend, (uint32_t) op1, (uint32_t) op2);
		default: return host_fmadd_d(addend, op1, op2);
	}
}

static uint64_t elem_add(unsigned size, uint64_t op1, uint64_t op2, uint32_t fpcr, uint32_t* flags)
{
	switch (size)
	{
		case 1: return fp_add(op1, op2, H_FMT, (fpcr & FPCR_FZ16) != 0, fpcr, flags, NULL);
		case 2: return host_fadd_s((uint32_t) op1, (uint32_t) op2);
		default: return host_fadd_d(op1, op2);
	}
}

static uint64_t elem_neg(unsigned size, uint64_t x)
{
	return x ^ (1ull << ((8u << size) - 1));
}

// ---- FEAT_JSCVT: FJCVTZS Wd, Dn --------------------------------------------------------------------------------
// 0001 1110 0111 1110 0000 00 Rn Rd. FPToFixedJS: Dn rounded towards zero, modulo 2^32; NZCV = 0Z00 with Z set
// when the result is exact (in range, no fraction, not -0, not a flushed denormal).

static bool fjcvtzs_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;
	uint32_t fpcr = state->fpsimd->fpcr;
	uint32_t flags = 0;
	struct vec vn = vec_read(state, insn_rn(insn));
	uint64_t bits = lane(&vn, 3, 0);
	struct fp x = fp_unpack(bits, D_FMT, (fpcr & FPCR_FZ) != 0, &flags);
	uint32_t result = 0;
	bool z = true;

	if (fp_is_nan(&x) || x.cls == FP_INF)
	{
		flags |= FPSR_IOC;
		z = false;
	}
	else if (x.cls == FP_ZERO)
	{
		// -0, or a denormal flushed to zero
		if (x.sign || (bits & ((1ull << 52) - 1)) != 0)
			z = false;
	}
	else
	{
		unsigned top = msb64(x.mant);
		uint64_t magnitude = 0; // the integer part, when it matters for the range (below 2^33)
		uint32_t low = 0;       // its low 32 bits
		bool big = false, inexact = false;
		if (x.exp >= 0)
		{
			big = (int) top + x.exp >= 33;
			if (!big)
				magnitude = x.mant << x.exp;
			low = x.exp >= 32 ? 0 : (uint32_t) (x.mant << x.exp);
		}
		else
		{
			unsigned shift = (unsigned) -x.exp;
			magnitude = shift >= 64 ? 0 : x.mant >> shift;
			inexact = shift >= 64 || (x.mant & ((1ull << shift) - 1)) != 0;
			low = (uint32_t) magnitude;
			big = magnitude >= (1ull << 33);
		}
		result = x.sign ? -low : low;
		if (big || magnitude > (x.sign ? 0x80000000ull : 0x7fffffffull))
		{
			flags |= FPSR_IOC;
			z = false;
		}
		else if (inexact)
		{
			flags |= FPSR_IXC;
			z = false;
		}
	}

	state->fpsimd->fpsr |= flags;
	arm64_insn_set_xreg(state, insn_rd(insn), result);
	arm64_insn_set_nzcv(state, z ? 0x40000000u : 0);
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_FRINTTS: FRINT32Z, FRINT32X, FRINT64Z, FRINT64X ------------------------------------------------------
// Scalar: 0001 1110 0 ftype 1 0100 op 10000 Rn Rd (ftype 0 single, 1 double; op<1> 64, op<0> X).
// Vector: 0 Q U 01110 0 sz 10000 1111 op 10 Rn Rd (sz 0 2S/4S, 1 2D; U: X; op: 64).
// FPRoundIntN: rounds to an integral value (Z: towards zero; X: in the FPCR mode; IXC when inexact) that
// must fit in a 32- or 64-bit integer; NaNs, infinities and values out of range give the most negative such
// integer and IOC.

static uint64_t frint_n(uint64_t bits, unsigned ebits, unsigned fbits, unsigned intsize, bool x_form, uint32_t fpcr,
		uint32_t* flags)
{
	struct fp x = fp_unpack(bits, ebits, fbits, (fpcr & FPCR_FZ) != 0, flags);
	unsigned rmode = x_form ? fpcr_rmode(fpcr) : RZ;
	uint64_t min_int = fp_sign_bit(ebits, fbits) | ((uint64_t) (fp_bias(ebits) + intsize - 1) << fbits);

	if (fp_is_nan(&x) || x.cls == FP_INF)
	{
		*flags |= FPSR_IOC;
		return min_int;
	}
	if (x.cls == FP_ZERO)
		return x.sign ? fp_sign_bit(ebits, fbits) : 0;

	uint64_t int_part;
	unsigned error = 0; // as in fp_round
	bool overflow = false;
	if (x.exp >= 0)
	{
		overflow = (int) msb64(x.mant) + x.exp >= 64;
		int_part = overflow ? 0 : x.mant << x.exp;
	}
	else
	{
		unsigned shift = (unsigned) -x.exp;
		if (shift >= 64)
		{
			int_part = 0;
			error = 1;
		}
		else
		{
			uint64_t rem = x.mant & ((1ull << shift) - 1);
			uint64_t half = 1ull << (shift - 1);
			int_part = x.mant >> shift;
			error = rem == 0 ? 0 : rem < half ? 1 : rem == half ? 2 : 3;
		}
	}
	bool round_up;
	switch (rmode)
	{
		case RN: round_up = error == 3 || (error == 2 && (int_part & 1)); break;
		case RP: round_up = error != 0 && !x.sign; break;
		case RM: round_up = error != 0 && x.sign; break;
		default: round_up = false; break;
	}
	if (round_up)
		int_part++;
	uint64_t limit = 1ull << (intsize - 1); // the magnitude of the most negative integer
	if (overflow || int_part > (x.sign ? limit : limit - 1))
	{
		*flags |= FPSR_IOC;
		return min_int;
	}
	if (error != 0)
		*flags |= FPSR_IXC;
	if (int_part == 0)
		return x.sign ? fp_sign_bit(ebits, fbits) : 0;

	// the integer is representable: re-encode it
	unsigned top = msb64(int_part);
	uint64_t frac = top <= fbits ? int_part << (fbits - top) : int_part >> (top - fbits);
	frac &= (1ull << fbits) - 1;
	return (x.sign ? fp_sign_bit(ebits, fbits) : 0) | ((uint64_t) (fp_bias(ebits) + (int) top) << fbits) | frac;
}

static bool frint_scalar_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;
	uint32_t fpcr = state->fpsimd->fpcr;
	uint32_t flags = 0;
	bool dbl = arm64_insn_bits(insn, 22, 1);
	unsigned intsize = arm64_insn_bits(insn, 16, 1) ? 64 : 32;
	bool x_form = arm64_insn_bits(insn, 15, 1);
	struct vec vn = vec_read(state, insn_rn(insn));
	struct vec result = { { 0, 0 } };

	if (dbl)
		set_lane(&result, 3, 0, frint_n(lane(&vn, 3, 0), D_FMT, intsize, x_form, fpcr, &flags));
	else
		set_lane(&result, 2, 0, frint_n(lane(&vn, 2, 0), S_FMT, intsize, x_form, fpcr, &flags));

	state->fpsimd->fpsr |= flags;
	vec_write(state, insn_rd(insn), result, true);
	state->regs->pc += 4;
	return true;
}

static bool frint_vector_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;
	uint32_t fpcr = state->fpsimd->fpcr;
	uint32_t flags = 0;
	bool q = insn_q(insn);
	bool dbl = arm64_insn_bits(insn, 22, 1);
	unsigned intsize = arm64_insn_bits(insn, 12, 1) ? 64 : 32;
	bool x_form = arm64_insn_bits(insn, 29, 1);
	unsigned size = dbl ? 3 : 2;
	unsigned elements = (q ? 16u : 8u) >> size;
	struct vec vn = vec_read(state, insn_rn(insn));
	struct vec result = { { 0, 0 } };

	for (unsigned e = 0; e < elements; e++)
	{
		uint64_t x = lane(&vn, size, e);
		set_lane(&result, size, e, dbl ? frint_n(x, D_FMT, intsize, x_form, fpcr, &flags)
				: frint_n(x, S_FMT, intsize, x_form, fpcr, &flags));
	}

	state->fpsimd->fpsr |= flags;
	vec_write(state, insn_rd(insn), result, q);
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_FCMA: FCMLA, FCADD -----------------------------------------------------------------------------------
// FCMLA (vector):     0 Q 1 01110 size 0 Rm 110 rot 1 Rn Rd
// FCADD:              0 Q 1 01110 size 0 Rm 111 rot 0 1 Rn Rd     (rot 0: #90, 1: #270)
// FCMLA (by element): 0 Q 1 01111 size L M Rm 0 rot 1 H 0 Rn Rd   (half: index H:L; single: index H)
// size 01 half (needs FEAT_FP16 too), 10 single, 11 double. Complex numbers are pairs of elements (real, imaginary).
// Each element is one FPMulAdd (fused) or FPAdd; nothing is fused across the pair.

static bool fcmla_common(uint32_t insn, struct arm64_insn_state* state, bool indexed)
{
	if (state->fpsimd == NULL)
		return false;
	uint32_t fpcr = state->fpsimd->fpcr;
	uint32_t flags = 0;
	bool q = insn_q(insn);
	unsigned size = arm64_insn_bits(insn, 22, 2);
	unsigned rot = indexed ? arm64_insn_bits(insn, 13, 2) : arm64_insn_bits(insn, 11, 2);
	unsigned elements = (q ? 16u : 8u) >> size;
	unsigned index = 0;
	if (indexed)
		index = size == 1 ? (arm64_insn_bits(insn, 11, 1) << 1) | arm64_insn_bits(insn, 21, 1)
				: arm64_insn_bits(insn, 11, 1);
	struct vec vn = vec_read(state, insn_rn(insn));
	struct vec vm = vec_read(state, insn_rm(insn));
	struct vec vd = vec_read(state, insn_rd(insn));
	struct vec result = { { 0, 0 } };

	struct arm64_insn_fp_saved saved = arm64_insn_fp_begin(state);
	for (unsigned e = 0; e < elements / 2; e++)
	{
		unsigned pair = indexed ? index : e;
		uint64_t m_re = lane(&vm, size, 2 * pair), m_im = lane(&vm, size, 2 * pair + 1);
		uint64_t n_re = lane(&vn, size, 2 * e), n_im = lane(&vn, size, 2 * e + 1);
		uint64_t el1, el2, el3, el4;
		switch (rot)
		{
			case 0: el1 = m_re; el2 = n_re; el3 = m_im; el4 = n_re; break;
			case 1: el1 = elem_neg(size, m_im); el2 = n_im; el3 = m_re; el4 = n_im; break;
			case 2: el1 = elem_neg(size, m_re); el2 = n_re; el3 = elem_neg(size, m_im); el4 = n_re; break;
			default: el1 = m_im; el2 = n_im; el3 = elem_neg(size, m_re); el4 = n_im; break;
		}
		set_lane(&result, size, 2 * e, elem_muladd(size, lane(&vd, size, 2 * e), el2, el1, fpcr, &flags));
		set_lane(&result, size, 2 * e + 1, elem_muladd(size, lane(&vd, size, 2 * e + 1), el4, el3, fpcr, &flags));
	}
	arm64_insn_fp_end(state, saved);

	state->fpsimd->fpsr |= flags;
	vec_write(state, insn_rd(insn), result, q);
	state->regs->pc += 4;
	return true;
}

static bool fcmla_vector_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	return fcmla_common(insn, state, false);
}

static bool fcmla_element_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	return fcmla_common(insn, state, true);
}

static bool fcadd_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;
	uint32_t fpcr = state->fpsimd->fpcr;
	uint32_t flags = 0;
	bool q = insn_q(insn);
	unsigned size = arm64_insn_bits(insn, 22, 2);
	bool rot270 = arm64_insn_bits(insn, 12, 1);
	unsigned elements = (q ? 16u : 8u) >> size;
	struct vec vn = vec_read(state, insn_rn(insn));
	struct vec vm = vec_read(state, insn_rm(insn));
	struct vec result = { { 0, 0 } };

	struct arm64_insn_fp_saved saved = arm64_insn_fp_begin(state);
	for (unsigned e = 0; e < elements / 2; e++)
	{
		uint64_t m_re = lane(&vm, size, 2 * e), m_im = lane(&vm, size, 2 * e + 1);
		uint64_t el1 = rot270 ? m_im : elem_neg(size, m_im);
		uint64_t el3 = rot270 ? elem_neg(size, m_re) : m_re;
		set_lane(&result, size, 2 * e, elem_add(size, lane(&vn, size, 2 * e), el1, fpcr, &flags));
		set_lane(&result, size, 2 * e + 1, elem_add(size, lane(&vn, size, 2 * e + 1), el3, fpcr, &flags));
	}
	arm64_insn_fp_end(state, saved);

	state->fpsimd->fpsr |= flags;
	vec_write(state, insn_rd(insn), result, q);
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_FHM: FMLAL, FMLAL2, FMLSL, FMLSL2 --------------------------------------------------------------------
// vector:     0 Q U 01110 S 0 1 Rm 1 U' 1 0 1 1 Rn Rd   (U'= !U; U: the "2" forms; S: subtract)
// by element: 0 Q U 01111 1 S L M Rm 1 S 0 0 H 0 Rn Rd  (U: the "2" forms; S: FMLSL; Rm is V0-V15; index H:L:M)
// FPMulAddH: half-precision products widened to single precision and added, fused, to the single-precision
// elements of Vd. The half inputs are flushed by FPCR.FZ16 (without IDC); the addend and the result follow
// FPCR.FZ. A widened half is never a single-precision denormal, so the host's FMADD on the exact widening does it.

// The exact single-precision value of a half (a NaN keeps its payload and stays signalling or quiet).
static uint32_t half_to_single(uint16_t h, bool fz16)
{
	uint32_t sign = (uint32_t) (h & 0x8000) << 16;
	uint32_t e = (h >> 10) & 0x1f;
	uint32_t frac = h & 0x3ff;
	if (e == 0)
	{
		if (frac == 0 || fz16)
			return sign;
		unsigned top = msb64(frac); // value = frac * 2^-24
		return sign | ((uint32_t) (top - 24 + 127) << 23) | ((frac << (23 - top)) & 0x7fffff);
	}
	if (e == 0x1f)
		return sign | 0x7f800000u | (frac << 13);
	return sign | ((e - 15 + 127) << 23) | (frac << 13);
}

static bool fmlal_common(uint32_t insn, struct arm64_insn_state* state, bool indexed)
{
	if (state->fpsimd == NULL)
		return false;
	uint32_t fpcr = state->fpsimd->fpcr;
	bool fz16 = (fpcr & FPCR_FZ16) != 0;
	bool q = insn_q(insn);
	bool part2 = arm64_insn_bits(insn, 29, 1);
	bool sub = indexed ? arm64_insn_bits(insn, 14, 1) : arm64_insn_bits(insn, 23, 1);
	unsigned elements = q ? 4 : 2;
	unsigned index = (arm64_insn_bits(insn, 11, 1) << 2) | (arm64_insn_bits(insn, 21, 1) << 1)
			| arm64_insn_bits(insn, 20, 1);
	struct vec vn = vec_read(state, insn_rn(insn));
	struct vec vm = vec_read(state, indexed ? arm64_insn_bits(insn, 16, 4) : insn_rm(insn));
	struct vec vd = vec_read(state, insn_rd(insn));
	struct vec result = { { 0, 0 } };

	struct arm64_insn_fp_saved saved = arm64_insn_fp_begin(state);
	for (unsigned e = 0; e < elements; e++)
	{
		unsigned i = e + (part2 ? elements : 0);
		uint16_t el1 = (uint16_t) lane(&vn, 1, i);
		uint16_t el2 = (uint16_t) lane(&vm, 1, indexed ? index : i);
		if (sub)
			el1 ^= 0x8000;
		uint32_t r = host_fmadd_s((uint32_t) lane(&vd, 2, e), half_to_single(el1, fz16), half_to_single(el2, fz16));
		set_lane(&result, 2, e, r);
	}
	arm64_insn_fp_end(state, saved);

	vec_write(state, insn_rd(insn), result, q);
	state->regs->pc += 4;
	return true;
}

static bool fmlal_vector_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	return fmlal_common(insn, state, false);
}

static bool fmlal_element_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	return fmlal_common(insn, state, true);
}

// ---- FEAT_BF16 -------------------------------------------------------------------------------------------------
// BFCVT Hd, Sn:            0001 1110 0110 0011 0100 00 Rn Rd
// BFCVTN{2} Vd.4H/8H, Vn.4S: 0 Q 00 1110 1010 0001 0110 10 Rn Rd   (Q: BFCVTN2, into the upper half)
// FPConvertBF: single to BFloat16, rounded in the FPCR mode, FZ flushing input and output, flags as usual.

static uint16_t single_to_bf16(uint32_t bits, uint32_t fpcr, uint32_t* flags)
{
	struct fp x = fp_unpack(bits, S_FMT, (fpcr & FPCR_FZ) != 0, flags);
	if (fp_is_nan(&x))
	{
		if (x.cls == FP_SNAN)
			*flags |= FPSR_IOC;
		if (fpcr & FPCR_DN)
			return 0x7fc0;
		return (uint16_t) ((bits | 0x00400000u) >> 16);
	}
	if (x.cls == FP_INF)
		return (uint16_t) fp_inf(x.sign, BF_FMT);
	if (x.cls == FP_ZERO)
		return x.sign ? 0x8000 : 0;
	return (uint16_t) fp_round(x.sign, x.mant, x.exp, BF_FMT, fpcr_rmode(fpcr), (fpcr & FPCR_FZ) != 0, false, flags);
}

static bool bfcvt_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;
	uint32_t flags = 0;
	struct vec vn = vec_read(state, insn_rn(insn));
	struct vec result = { { 0, 0 } };
	set_lane(&result, 1, 0, single_to_bf16((uint32_t) lane(&vn, 2, 0), state->fpsimd->fpcr, &flags));
	state->fpsimd->fpsr |= flags;
	vec_write(state, insn_rd(insn), result, true);
	state->regs->pc += 4;
	return true;
}

static bool bfcvtn_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;
	uint32_t flags = 0;
	bool q = insn_q(insn);
	struct vec vn = vec_read(state, insn_rn(insn));
	struct vec result = vec_read(state, insn_rd(insn));
	for (unsigned e = 0; e < 4; e++)
		set_lane(&result, 1, e + (q ? 4 : 0), single_to_bf16((uint32_t) lane(&vn, 2, e), state->fpsimd->fpcr, &flags));
	state->fpsimd->fpsr |= flags;
	vec_write(state, insn_rd(insn), result, q);
	state->regs->pc += 4;
	return true;
}

// BFDOT (vector):     0 Q 1 01110 010 Rm 1111 11 Rn Rd
// BFDOT (by element): 0 Q 0 01111 01 L M Rm 1111 H 0 Rn Rd      (index H:L picks a pair of Vm)
// BFMMLA:             0110 1110 010 Rm 1110 11 Rn Rd
// BFDotAdd without FEAT_EBF16 (or with FPCR.EBF 0): the products and sums are rounded to odd in single precision,
// denormal inputs and results are zero, any NaN gives the default NaN, the FPCR is ignored and no flag is raised.

// BFMulH: the product of two BFloat16 values in single precision.
static uint32_t bf_mul(uint16_t op1, uint16_t op2)
{
	struct fp x = fp_unpack(op1, BF_FMT, true, NULL), y = fp_unpack(op2, BF_FMT, true, NULL);
	if (fp_is_nan(&x) || fp_is_nan(&y))
		return 0x7fc00000u;
	bool sign = x.sign ^ y.sign;
	if ((x.cls == FP_INF && y.cls == FP_ZERO) || (x.cls == FP_ZERO && y.cls == FP_INF))
		return 0x7fc00000u;
	if (x.cls == FP_INF || y.cls == FP_INF)
		return (uint32_t) fp_inf(sign, S_FMT);
	if (x.cls == FP_ZERO || y.cls == FP_ZERO)
		return sign ? 0x80000000u : 0;
	return (uint32_t) fp_round(sign, x.mant * y.mant, x.exp + y.exp, S_FMT, RO, true, true, NULL);
}

// FPAdd_BF16: single-precision addition with the same behaviours.
static uint32_t bf_add(uint32_t op1, uint32_t op2)
{
	struct fp x = fp_unpack(op1, S_FMT, true, NULL), y = fp_unpack(op2, S_FMT, true, NULL);
	if (fp_is_nan(&x) || fp_is_nan(&y))
		return 0x7fc00000u;
	bool inf1 = x.cls == FP_INF, inf2 = y.cls == FP_INF;
	if (inf1 && inf2 && x.sign != y.sign)
		return 0x7fc00000u;
	if ((inf1 && !x.sign) || (inf2 && !y.sign))
		return 0x7f800000u;
	if (inf1 || inf2)
		return 0xff800000u;
	bool zero1 = x.cls == FP_ZERO, zero2 = y.cls == FP_ZERO;
	if (zero1 && zero2)
		return x.sign == y.sign && x.sign ? 0x80000000u : 0;
	struct fp sum;
	if (zero1)
		sum = y;
	else if (zero2)
		sum = x;
	else if (!fp_add_exact(x, y, &sum))
		return 0;
	return (uint32_t) fp_round(sum.sign, sum.mant, sum.exp, S_FMT, RO, true, true, NULL);
}

static uint32_t bf_dot_add(uint32_t addend, uint16_t a1, uint16_t b1, uint16_t a2, uint16_t b2)
{
	return bf_add(addend, bf_add(bf_mul(a1, a2), bf_mul(b1, b2)));
}

static bool bfdot_common(uint32_t insn, struct arm64_insn_state* state, bool indexed)
{
	if (state->fpsimd == NULL)
		return false;
	bool q = insn_q(insn);
	unsigned elements = q ? 4 : 2;
	unsigned index = (arm64_insn_bits(insn, 11, 1) << 1) | arm64_insn_bits(insn, 21, 1);
	struct vec vn = vec_read(state, insn_rn(insn));
	struct vec vm = vec_read(state, insn_rm(insn));
	struct vec vd = vec_read(state, insn_rd(insn));
	struct vec result = { { 0, 0 } };

	for (unsigned e = 0; e < elements; e++)
	{
		unsigned pair = indexed ? index : e;
		set_lane(&result, 2, e, bf_dot_add((uint32_t) lane(&vd, 2, e),
				(uint16_t) lane(&vn, 1, 2 * e), (uint16_t) lane(&vn, 1, 2 * e + 1),
				(uint16_t) lane(&vm, 1, 2 * pair), (uint16_t) lane(&vm, 1, 2 * pair + 1)));
	}

	vec_write(state, insn_rd(insn), result, q);
	state->regs->pc += 4;
	return true;
}

static bool bfdot_vector_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	return bfdot_common(insn, state, false);
}

static bool bfdot_element_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	return bfdot_common(insn, state, true);
}

// BFMatMulAdd: Vd (2x2 single) += Vn (2x4 BFloat16) * Vm^T (Vm: 2x4), each element by two BFDotAdd steps.
static bool bfmmla_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;
	struct vec vn = vec_read(state, insn_rn(insn));
	struct vec vm = vec_read(state, insn_rm(insn));
	struct vec vd = vec_read(state, insn_rd(insn));
	struct vec result = { { 0, 0 } };

	for (unsigned i = 0; i < 2; i++)
		for (unsigned j = 0; j < 2; j++)
		{
			uint32_t sum = (uint32_t) lane(&vd, 2, 2 * i + j);
			for (unsigned k = 0; k < 2; k++)
				sum = bf_dot_add(sum, (uint16_t) lane(&vn, 1, 4 * i + 2 * k), (uint16_t) lane(&vn, 1, 4 * i + 2 * k + 1),
						(uint16_t) lane(&vm, 1, 4 * j + 2 * k), (uint16_t) lane(&vm, 1, 4 * j + 2 * k + 1));
			set_lane(&result, 2, 2 * i + j, sum);
		}

	vec_write(state, insn_rd(insn), result, true);
	state->regs->pc += 4;
	return true;
}

// BFMLALB/T (vector):     0 Q 1 01110 110 Rm 1111 11 Rn Rd         (Q 0: B, the even elements; 1: T, the odd ones)
// BFMLALB/T (by element): 0 Q 0 01111 11 L M Rm 1111 H 0 Rn Rd      (Rm is V0-V15; index H:L:M)
// FPMulAdd in single precision of the BFloat16 values (exactly widened) under the FPCR, as FMADD does.
static bool bfmlal_common(uint32_t insn, struct arm64_insn_state* state, bool indexed)
{
	if (state->fpsimd == NULL)
		return false;
	unsigned sel = insn_q(insn);
	unsigned index = (arm64_insn_bits(insn, 11, 1) << 2) | (arm64_insn_bits(insn, 21, 1) << 1)
			| arm64_insn_bits(insn, 20, 1);
	struct vec vn = vec_read(state, insn_rn(insn));
	struct vec vm = vec_read(state, indexed ? arm64_insn_bits(insn, 16, 4) : insn_rm(insn));
	struct vec vd = vec_read(state, insn_rd(insn));
	struct vec result = { { 0, 0 } };

	struct arm64_insn_fp_saved saved = arm64_insn_fp_begin(state);
	for (unsigned e = 0; e < 4; e++)
	{
		uint32_t el1 = (uint32_t) lane(&vn, 1, 2 * e + sel) << 16;
		uint32_t el2 = (uint32_t) lane(&vm, 1, indexed ? index : 2 * e + sel) << 16;
		set_lane(&result, 2, e, host_fmadd_s((uint32_t) lane(&vd, 2, e), el1, el2));
	}
	arm64_insn_fp_end(state, saved);

	vec_write(state, insn_rd(insn), result, true);
	state->regs->pc += 4;
	return true;
}

static bool bfmlal_vector_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	return bfmlal_common(insn, state, false);
}

static bool bfmlal_element_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	return bfmlal_common(insn, state, true);
}

// ---- the table -------------------------------------------------------------------------------------------------

#define FULL_MASK 0xfffffc00u          // all but Rn, Rd
#define FRINT_VEC_MASK 0xbffffc00u     // Q free
#define FRINT_VEC_2D_MASK 0xfffffc00u
#define FCMLA_MASK 0xbfe0e400u         // Q, Rm, rot free
#define FCMLA_2D_MASK 0xffe0e400u
#define FCADD_MASK 0xbfe0ec00u         // Q, Rm, rot free
#define FCADD_2D_MASK 0xffe0ec00u
#define FCMLA_4H_ELEM_MASK 0xffc09c00u // L, M:Rm, rot free (H 0)
#define FCMLA_8H_ELEM_MASK 0xffc09400u // L, H, M:Rm, rot free
#define FCMLA_4S_ELEM_MASK 0xffe09400u // H, M:Rm, rot free (L 0)
#define FMLAL_MASK 0xbfe0fc00u         // Q, Rm free
#define FMLAL_ELEM_MASK 0xbfc0f400u    // Q, L, M, Rm, H free
#define BFDOT_MASK 0xbfe0fc00u
#define BFDOT_ELEM_MASK 0xbfc0f400u
#define BF_Q_MASK 0xffe0fc00u          // Rm free
#define BFMLAL_ELEM_MASK 0xffc0f400u   // L, M, Rm, H free

const struct arm64_insn_entry arm64_insn_table_fp[] = {
	{ FULL_MASK, 0x1e7e0000u, "FJCVTZS", "FEAT_JSCVT", NULL, fjcvtzs_emulate },

	{ FULL_MASK, 0x1e284000u, "FRINT32Z (scalar, single)", "FEAT_FRINTTS", NULL, frint_scalar_emulate },
	{ FULL_MASK, 0x1e28c000u, "FRINT32X (scalar, single)", "FEAT_FRINTTS", NULL, frint_scalar_emulate },
	{ FULL_MASK, 0x1e294000u, "FRINT64Z (scalar, single)", "FEAT_FRINTTS", NULL, frint_scalar_emulate },
	{ FULL_MASK, 0x1e29c000u, "FRINT64X (scalar, single)", "FEAT_FRINTTS", NULL, frint_scalar_emulate },
	{ FULL_MASK, 0x1e684000u, "FRINT32Z (scalar, double)", "FEAT_FRINTTS", NULL, frint_scalar_emulate },
	{ FULL_MASK, 0x1e68c000u, "FRINT32X (scalar, double)", "FEAT_FRINTTS", NULL, frint_scalar_emulate },
	{ FULL_MASK, 0x1e694000u, "FRINT64Z (scalar, double)", "FEAT_FRINTTS", NULL, frint_scalar_emulate },
	{ FULL_MASK, 0x1e69c000u, "FRINT64X (scalar, double)", "FEAT_FRINTTS", NULL, frint_scalar_emulate },
	{ FRINT_VEC_MASK, 0x0e21e800u, "FRINT32Z (vector, 2S/4S)", "FEAT_FRINTTS", NULL, frint_vector_emulate },
	{ FRINT_VEC_MASK, 0x2e21e800u, "FRINT32X (vector, 2S/4S)", "FEAT_FRINTTS", NULL, frint_vector_emulate },
	{ FRINT_VEC_MASK, 0x0e21f800u, "FRINT64Z (vector, 2S/4S)", "FEAT_FRINTTS", NULL, frint_vector_emulate },
	{ FRINT_VEC_MASK, 0x2e21f800u, "FRINT64X (vector, 2S/4S)", "FEAT_FRINTTS", NULL, frint_vector_emulate },
	{ FRINT_VEC_2D_MASK, 0x4e61e800u, "FRINT32Z (vector, 2D)", "FEAT_FRINTTS", NULL, frint_vector_emulate },
	{ FRINT_VEC_2D_MASK, 0x6e61e800u, "FRINT32X (vector, 2D)", "FEAT_FRINTTS", NULL, frint_vector_emulate },
	{ FRINT_VEC_2D_MASK, 0x4e61f800u, "FRINT64Z (vector, 2D)", "FEAT_FRINTTS", NULL, frint_vector_emulate },
	{ FRINT_VEC_2D_MASK, 0x6e61f800u, "FRINT64X (vector, 2D)", "FEAT_FRINTTS", NULL, frint_vector_emulate },

	{ FCMLA_MASK, 0x2e40c400u, "FCMLA (vector, half)", "FEAT_FCMA", NULL, fcmla_vector_emulate },
	{ FCMLA_MASK, 0x2e80c400u, "FCMLA (vector, single)", "FEAT_FCMA", NULL, fcmla_vector_emulate },
	{ FCMLA_2D_MASK, 0x6ec0c400u, "FCMLA (vector, double)", "FEAT_FCMA", NULL, fcmla_vector_emulate },
	{ FCADD_MASK, 0x2e40e400u, "FCADD (half)", "FEAT_FCMA", NULL, fcadd_emulate },
	{ FCADD_MASK, 0x2e80e400u, "FCADD (single)", "FEAT_FCMA", NULL, fcadd_emulate },
	{ FCADD_2D_MASK, 0x6ec0e400u, "FCADD (double)", "FEAT_FCMA", NULL, fcadd_emulate },
	{ FCMLA_4H_ELEM_MASK, 0x2f401000u, "FCMLA (by element, 4H)", "FEAT_FCMA", NULL, fcmla_element_emulate },
	{ FCMLA_8H_ELEM_MASK, 0x6f401000u, "FCMLA (by element, 8H)", "FEAT_FCMA", NULL, fcmla_element_emulate },
	{ FCMLA_4S_ELEM_MASK, 0x6f801000u, "FCMLA (by element, 4S)", "FEAT_FCMA", NULL, fcmla_element_emulate },

	{ FMLAL_MASK, 0x0e20ec00u, "FMLAL (vector)", "FEAT_FHM", NULL, fmlal_vector_emulate },
	{ FMLAL_MASK, 0x2e20cc00u, "FMLAL2 (vector)", "FEAT_FHM", NULL, fmlal_vector_emulate },
	{ FMLAL_MASK, 0x0ea0ec00u, "FMLSL (vector)", "FEAT_FHM", NULL, fmlal_vector_emulate },
	{ FMLAL_MASK, 0x2ea0cc00u, "FMLSL2 (vector)", "FEAT_FHM", NULL, fmlal_vector_emulate },
	{ FMLAL_ELEM_MASK, 0x0f800000u, "FMLAL (by element)", "FEAT_FHM", NULL, fmlal_element_emulate },
	{ FMLAL_ELEM_MASK, 0x2f808000u, "FMLAL2 (by element)", "FEAT_FHM", NULL, fmlal_element_emulate },
	{ FMLAL_ELEM_MASK, 0x0f804000u, "FMLSL (by element)", "FEAT_FHM", NULL, fmlal_element_emulate },
	{ FMLAL_ELEM_MASK, 0x2f80c000u, "FMLSL2 (by element)", "FEAT_FHM", NULL, fmlal_element_emulate },

	{ FULL_MASK, 0x1e634000u, "BFCVT", "FEAT_BF16", NULL, bfcvt_emulate },
	{ FULL_MASK, 0x0ea16800u, "BFCVTN", "FEAT_BF16", NULL, bfcvtn_emulate },
	{ FULL_MASK, 0x4ea16800u, "BFCVTN2", "FEAT_BF16", NULL, bfcvtn_emulate },
	{ BFDOT_MASK, 0x2e40fc00u, "BFDOT (vector)", "FEAT_BF16", NULL, bfdot_vector_emulate },
	{ BFDOT_ELEM_MASK, 0x0f40f000u, "BFDOT (by element)", "FEAT_BF16", NULL, bfdot_element_emulate },
	{ BF_Q_MASK, 0x6e40ec00u, "BFMMLA", "FEAT_BF16", NULL, bfmmla_emulate },
	{ BF_Q_MASK, 0x2ec0fc00u, "BFMLALB (vector)", "FEAT_BF16", NULL, bfmlal_vector_emulate },
	{ BF_Q_MASK, 0x6ec0fc00u, "BFMLALT (vector)", "FEAT_BF16", NULL, bfmlal_vector_emulate },
	{ BFMLAL_ELEM_MASK, 0x0fc0f000u, "BFMLALB (by element)", "FEAT_BF16", NULL, bfmlal_element_emulate },
	{ BFMLAL_ELEM_MASK, 0x4fc0f000u, "BFMLALT (by element)", "FEAT_BF16", NULL, bfmlal_element_emulate },
};

const unsigned arm64_insn_table_fp_count = sizeof(arm64_insn_table_fp) / sizeof(arm64_insn_table_fp[0]);

#endif // arm64
