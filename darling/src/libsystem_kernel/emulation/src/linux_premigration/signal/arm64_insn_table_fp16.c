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

// FEAT_FP16: half-precision data processing, scalar and vector (see arm64_insn_table.c for how to add an
// instruction). The FCMA and FHM forms are in arm64_insn_table_fp.c; FCVT between half and single/double, and the
// half-precision loads, stores and FMOV to/from S/D, are Armv8.0.
//
// Armv8.0 has no half-precision arithmetic, so the emulations implement it here in integer arithmetic, following
// the pseudocode of the Arm ARM (FPUnpack, FPRoundBase, FPProcessNaNs, FPMulAdd, FPToFixed, FPRoundInt,
// FPRecipEstimate...) with FPCR.AH 0: FPCR.FZ16 flushes half inputs (without IDC) and tiny results (with UFC),
// FPCR.DN selects the default NaN, FPCR.RMode rounds, and FPCR.FZ and FPCR.AHP do not matter. Sums and products of
// half-precision values are exact in 64 bits (fused multiply-add in 128), so every operation rounds once, from the
// exact value or from enough bits and a sticky bit.
//
// Only the instructions that just move bits have Armv8.0 replacements: FMOV (register, general and immediate),
// FABS and FNEG (scalar and vector), FCSEL, and the vector FMOV (immediate). Everything else is emulate-only.

#include <darling/emulation/linux_premigration/signal/arm64_insn_emu.h>

#if defined(__aarch64__) || defined(__arm64__)

// ---- binary16 arithmetic ---------------------------------------------------------------------------------------

#define FPSR_IOC 0x01u
#define FPSR_DZC 0x02u
#define FPSR_OFC 0x04u
#define FPSR_UFC 0x08u
#define FPSR_IXC 0x10u

#define FPCR_FZ16 (1u << 19)
#define FPCR_DN (1u << 25)

// rounding modes: FPCR.RMode values, and ties away from zero (FCVTA*, FRINTA)
enum
{
	ROUND_TIEEVEN = 0,
	ROUND_POSINF = 1,
	ROUND_NEGINF = 2,
	ROUND_ZERO = 3,
	ROUND_TIEAWAY = 4,
};

#define H_DEFAULT_NAN 0x7e00u
#define H_INF 0x7c00u
#define H_MAX_NORMAL 0x7bffu
#define H_ONE 0x3c00u
#define H_TWO 0x4000u
#define H_ONE_POINT_FIVE 0x3e00u

struct fp16_ctx
{
	uint32_t fpcr;
	uint32_t flags; // FPSR exception bits raised
};

static unsigned fpcr_rounding(const struct fp16_ctx* c)
{
	return (c->fpcr >> 22) & 3;
}

enum fp_type
{
	T_ZERO,
	T_NUM, // normal or denormal
	T_INF,
	T_QNAN,
	T_SNAN,
};

// value = mant * 2^exp for T_NUM
struct fp_val
{
	enum fp_type type;
	unsigned sign;
	uint32_t mant;
	int exp;
};

static bool is_nan(enum fp_type t)
{
	return t == T_QNAN || t == T_SNAN;
}

// FPUnpack for N = 16: FPCR.FZ16 flushes denormals to zero, raising nothing.
static struct fp_val unpack(const struct fp16_ctx* c, uint16_t x)
{
	struct fp_val v;
	unsigned e = (x >> 10) & 0x1f;
	unsigned f = x & 0x3ff;

	v.sign = x >> 15;
	v.mant = 0;
	v.exp = 0;
	if (e == 0)
	{
		if (f == 0 || (c->fpcr & FPCR_FZ16))
			v.type = T_ZERO;
		else
		{
			v.type = T_NUM;
			v.mant = f;
			v.exp = -24;
		}
	}
	else if (e == 0x1f)
		v.type = f == 0 ? T_INF : (f & 0x200) ? T_QNAN : T_SNAN;
	else
	{
		v.type = T_NUM;
		v.mant = f | 0x400;
		v.exp = (int) e - 25;
	}
	return v;
}

static uint16_t h_zero(unsigned sign) { return (uint16_t) (sign << 15); }
static uint16_t h_inf(unsigned sign) { return (uint16_t) ((sign << 15) | H_INF); }

static uint16_t default_nan(struct fp16_ctx* c, unsigned exc)
{
	c->flags |= exc;
	return H_DEFAULT_NAN;
}

// FPRoundBase for N = 16 (FPCR.AH 0): rounds (m + sticky) * 2^e, m nonzero and sticky a nonzero amount below the
// last bit of m, with tininess detected before rounding.
static uint16_t round16(struct fp16_ctx* c, unsigned sign, uint64_t m, int e, bool sticky, unsigned rounding)
{
	int x = 63 - __builtin_clzll(m) + e; // the value is in [2^x, 2^(x+1))
	int biased;
	int shift;
	uint64_t mant;
	unsigned half;
	bool rest, inexact, up, overflow_to_inf;
	uint16_t result;

	if ((c->fpcr & FPCR_FZ16) && x < -14)
	{
		c->flags |= FPSR_UFC;
		return h_zero(sign);
	}

	biased = x + 15;
	if (biased < 0)
		biased = 0;
	// the exponent of the last bit of the result, and how far that is above the last bit of m
	shift = (biased > 0 ? x - 10 : -24) - e;
	if (shift <= 0)
	{
		mant = m << -shift;
		half = 0;
		rest = sticky;
	}
	else if (shift < 64)
	{
		mant = m >> shift;
		half = (unsigned) (m >> (shift - 1)) & 1;
		rest = (m & ((1ull << (shift - 1)) - 1)) != 0 || sticky;
	}
	else
	{
		mant = 0;
		half = shift == 64 ? (unsigned) (m >> 63) : 0;
		rest = shift > 64 || (m << 1) != 0 || sticky;
	}
	inexact = half || rest;

	if (biased == 0 && inexact)
		c->flags |= FPSR_UFC;

	switch (rounding)
	{
		case ROUND_TIEEVEN:
			up = half && (rest || (mant & 1));
			overflow_to_inf = true;
			break;
		case ROUND_POSINF:
			up = inexact && !sign;
			overflow_to_inf = !sign;
			break;
		case ROUND_NEGINF:
			up = inexact && sign;
			overflow_to_inf = sign;
			break;
		case ROUND_TIEAWAY:
			up = half;
			overflow_to_inf = true;
			break;
		default:
			up = false;
			overflow_to_inf = false;
			break;
	}

	if (up)
	{
		mant++;
		if (biased == 0 && mant == 0x400)
			biased = 1;
		else if (mant == 0x800)
		{
			biased++;
			mant = 0x400;
		}
	}

	if (biased >= 0x1f)
	{
		result = overflow_to_inf ? H_INF : H_MAX_NORMAL;
		c->flags |= FPSR_OFC;
		inexact = true;
	}
	else
		result = (uint16_t) (((unsigned) biased << 10) | (mant & 0x3ff));

	if (inexact)
		c->flags |= FPSR_IXC;
	return (uint16_t) (result | (sign << 15));
}

// The same for a 128-bit magnitude.
static uint16_t round16_wide(struct fp16_ctx* c, unsigned sign, unsigned __int128 m, int e, unsigned rounding)
{
	uint64_t high = (uint64_t) (m >> 64);
	bool sticky = false;

	if (high != 0)
	{
		unsigned shift = 64 - __builtin_clzll(high);
		sticky = (m & (((unsigned __int128) 1 << shift) - 1)) != 0;
		m >>= shift;
		e += (int) shift;
	}
	return round16(c, sign, (uint64_t) m, e, sticky, rounding);
}

// A numeric result: an exact zero takes its sign from the rounding mode.
static uint16_t round16_signed(struct fp16_ctx* c, __int128 value, int e, unsigned rounding)
{
	if (value == 0)
		return h_zero(rounding == ROUND_NEGINF);
	if (value < 0)
		return round16_wide(c, 1, (unsigned __int128) -value, e, rounding);
	return round16_wide(c, 0, (unsigned __int128) value, e, rounding);
}

// FPProcessNaN
static uint16_t process_nan(struct fp16_ctx* c, uint16_t x)
{
	if (!(x & 0x200))
	{
		c->flags |= FPSR_IOC;
		x |= 0x200;
	}
	return (c->fpcr & FPCR_DN) ? H_DEFAULT_NAN : x;
}

// FPProcessNaNs: true (and *result) when an operand is a NaN.
static bool process_nans(struct fp16_ctx* c, const struct fp_val* v1, uint16_t op1, const struct fp_val* v2,
		uint16_t op2, uint16_t* result)
{
	if (v1->type == T_SNAN)
		*result = process_nan(c, op1);
	else if (v2->type == T_SNAN)
		*result = process_nan(c, op2);
	else if (v1->type == T_QNAN)
		*result = process_nan(c, op1);
	else if (v2->type == T_QNAN)
		*result = process_nan(c, op2);
	else
		return false;
	return true;
}

static bool process_nans3(struct fp16_ctx* c, const struct fp_val* v1, uint16_t op1, const struct fp_val* v2,
		uint16_t op2, const struct fp_val* v3, uint16_t op3, uint16_t* result)
{
	if (v1->type == T_SNAN)
		*result = process_nan(c, op1);
	else if (v2->type == T_SNAN)
		*result = process_nan(c, op2);
	else if (v3->type == T_SNAN)
		*result = process_nan(c, op3);
	else if (v1->type == T_QNAN)
		*result = process_nan(c, op1);
	else if (v2->type == T_QNAN)
		*result = process_nan(c, op2);
	else if (v3->type == T_QNAN)
		*result = process_nan(c, op3);
	else
		return false;
	return true;
}

static int64_t signed_mant(const struct fp_val* v)
{
	return v->sign ? -(int64_t) v->mant : (int64_t) v->mant;
}

// FPAdd, and FPSub (sub: op2 negated after NaN processing)
static uint16_t fp_add(struct fp16_ctx* c, uint16_t op1, uint16_t op2, bool sub)
{
	struct fp_val v1 = unpack(c, op1), v2 = unpack(c, op2);
	uint16_t result;
	int e;

	if (process_nans(c, &v1, op1, &v2, op2, &result))
		return result;
	if (sub)
		v2.sign ^= 1;
	if (v1.type == T_INF && v2.type == T_INF && v1.sign != v2.sign)
		return default_nan(c, FPSR_IOC);
	if (v1.type == T_INF)
		return h_inf(v1.sign);
	if (v2.type == T_INF)
		return h_inf(v2.sign);
	if (v1.type == T_ZERO && v2.type == T_ZERO && v1.sign == v2.sign)
		return h_zero(v1.sign);
	// zeros have mantissa 0; exponents of half values are -24..5, so the aligned sum takes at most 41 bits
	if (v1.type == T_ZERO)
		v1.exp = v2.exp;
	if (v2.type == T_ZERO)
		v2.exp = v1.exp;
	e = v1.exp < v2.exp ? v1.exp : v2.exp;
	return round16_signed(c, (signed_mant(&v1) << (v1.exp - e)) + (signed_mant(&v2) << (v2.exp - e)), e,
			fpcr_rounding(c));
}

// FPMul, and FPMulX (inf * 0 is 2)
static uint16_t fp_mul(struct fp16_ctx* c, uint16_t op1, uint16_t op2, bool mulx)
{
	struct fp_val v1 = unpack(c, op1), v2 = unpack(c, op2);
	unsigned sign = v1.sign ^ v2.sign;
	uint16_t result;

	if (process_nans(c, &v1, op1, &v2, op2, &result))
		return result;
	if ((v1.type == T_INF && v2.type == T_ZERO) || (v1.type == T_ZERO && v2.type == T_INF))
		return mulx ? (uint16_t) ((sign << 15) | H_TWO) : default_nan(c, FPSR_IOC);
	if (v1.type == T_INF || v2.type == T_INF)
		return h_inf(sign);
	if (v1.type == T_ZERO || v2.type == T_ZERO)
		return h_zero(sign);
	return round16(c, sign, (uint64_t) v1.mant * v2.mant, v1.exp + v2.exp, false, fpcr_rounding(c));
}

static uint16_t fp_div(struct fp16_ctx* c, uint16_t op1, uint16_t op2)
{
	struct fp_val v1 = unpack(c, op1), v2 = unpack(c, op2);
	unsigned sign = v1.sign ^ v2.sign;
	uint16_t result;
	uint64_t n, q;

	if (process_nans(c, &v1, op1, &v2, op2, &result))
		return result;
	if ((v1.type == T_INF && v2.type == T_INF) || (v1.type == T_ZERO && v2.type == T_ZERO))
		return default_nan(c, FPSR_IOC);
	if (v1.type == T_INF || v2.type == T_ZERO)
	{
		if (v1.type != T_INF)
			c->flags |= FPSR_DZC;
		return h_inf(sign);
	}
	if (v1.type == T_ZERO || v2.type == T_INF)
		return h_zero(sign);
	// a quotient of at least 29 bits, and the remainder as the sticky bit
	n = (uint64_t) v1.mant << 40;
	q = n / v2.mant;
	return round16(c, sign, q, v1.exp - v2.exp - 40, q * v2.mant != n, fpcr_rounding(c));
}

static uint64_t isqrt(uint64_t n)
{
	uint64_t root = 0, bit = 1ull << 62;

	while (bit > n)
		bit >>= 2;
	while (bit != 0)
	{
		if (n >= root + bit)
		{
			n -= root + bit;
			root = (root >> 1) + bit;
		}
		else
			root >>= 1;
		bit >>= 2;
	}
	return root;
}

static uint16_t fp_sqrt(struct fp16_ctx* c, uint16_t op)
{
	struct fp_val v = unpack(c, op);
	uint64_t m, r;
	int e;

	if (is_nan(v.type))
		return process_nan(c, op);
	if (v.type == T_ZERO)
		return h_zero(v.sign);
	if (v.sign)
		return default_nan(c, FPSR_IOC);
	if (v.type == T_INF)
		return H_INF;
	m = v.mant;
	e = v.exp;
	if (e & 1)
	{
		m <<= 1;
		e--;
	}
	// a root of at least 24 bits
	m <<= 48;
	r = isqrt(m);
	return round16(c, 0, r, (e - 48) / 2, r * r != m, fpcr_rounding(c));
}

// value comparisons of non-NaN operands: -1, 0, 1
static int compare_values(const struct fp_val* v1, const struct fp_val* v2)
{
	int s1, s2, e;
	int64_t a, b;

	if (v1->type == T_ZERO && v2->type == T_ZERO)
		return 0;
	s1 = v1->type == T_ZERO ? 0 : v1->sign ? -1 : 1;
	s2 = v2->type == T_ZERO ? 0 : v2->sign ? -1 : 1;
	if (s1 != s2)
		return s1 < s2 ? -1 : 1;
	// same sign, both nonzero
	if (v1->type == T_INF || v2->type == T_INF)
	{
		if (v1->type == v2->type)
			return 0;
		return (v1->type == T_INF) == (s1 > 0) ? 1 : -1;
	}
	e = v1->exp < v2->exp ? v1->exp : v2->exp;
	a = signed_mant(v1) << (v1->exp - e);
	b = signed_mant(v2) << (v2->exp - e);
	return a < b ? -1 : a > b ? 1 : 0;
}

// FPMax/FPMin, and FPMaxNM/FPMinNM (a quiet NaN against a number is replaced by an infinity that loses)
static uint16_t fp_maxmin(struct fp16_ctx* c, uint16_t op1, uint16_t op2, bool max, bool nm)
{
	struct fp_val v1 = unpack(c, op1), v2 = unpack(c, op2);
	const struct fp_val* chosen;
	uint16_t chosen_op;
	uint16_t result;
	int cmp;

	if (nm)
	{
		if (v1.type == T_QNAN && v2.type != T_QNAN)
		{
			op1 = h_inf(max);
			v1 = unpack(c, op1);
		}
		else if (v1.type != T_QNAN && v2.type == T_QNAN)
		{
			op2 = h_inf(max);
			v2 = unpack(c, op2);
		}
	}
	if (process_nans(c, &v1, op1, &v2, op2, &result))
		return result;
	cmp = compare_values(&v1, &v2);
	if (max ? cmp > 0 : cmp < 0)
	{
		chosen = &v1;
		chosen_op = op1;
	}
	else
	{
		chosen = &v2;
		chosen_op = op2;
	}
	if (chosen->type == T_INF)
		return h_inf(chosen->sign);
	if (chosen->type == T_ZERO)
		return h_zero(max ? (v1.sign & v2.sign) : (v1.sign | v2.sign));
	// a number rounds to itself (FPRound): nothing is raised
	return chosen_op;
}

// FPMulAdd: addend + op1 * op2 (the callers negate operands, NaNs included, as FPNeg does)
static uint16_t fp_muladd(struct fp16_ctx* c, uint16_t addend, uint16_t op1, uint16_t op2)
{
	struct fp_val va = unpack(c, addend), v1 = unpack(c, op1), v2 = unpack(c, op2);
	bool inf1 = v1.type == T_INF, inf2 = v2.type == T_INF;
	bool zero1 = v1.type == T_ZERO, zero2 = v2.type == T_ZERO;
	unsigned sign_p = v1.sign ^ v2.sign;
	bool inf_p = inf1 || inf2, zero_p = zero1 || zero2;
	uint16_t result;
	__int128 product, sum;
	int ep, e;

	bool done = process_nans3(c, &va, addend, &v1, op1, &v2, op2, &result);
	if (va.type == T_QNAN && ((inf1 && zero2) || (zero1 && inf2)))
		return default_nan(c, FPSR_IOC);
	if (done)
		return result;

	if ((inf1 && zero2) || (zero1 && inf2) || (va.type == T_INF && inf_p && va.sign != sign_p))
		return default_nan(c, FPSR_IOC);
	if ((va.type == T_INF && !va.sign) || (inf_p && !sign_p))
		return H_INF;
	if ((va.type == T_INF && va.sign) || (inf_p && sign_p))
		return h_inf(1);
	if (va.type == T_ZERO && zero_p && va.sign == sign_p)
		return h_zero(va.sign);

	// exact in 128 bits: product exponents are -48..10, addend exponents -24..5
	product = (__int128) ((uint64_t) v1.mant * v2.mant);
	if (sign_p)
		product = -product;
	ep = v1.exp + v2.exp;
	if (zero_p)
		ep = va.exp;
	if (va.type == T_ZERO)
		va.exp = ep;
	e = ep < va.exp ? ep : va.exp;
	sum = (product << (ep - e)) + ((__int128) signed_mant(&va) << (va.exp - e));
	return round16_signed(c, sum, e, fpcr_rounding(c));
}

// FPRecipStepFused (2 - op1 * op2) and FPRSqrtStepFused ((3 - op1 * op2) / 2)
static uint16_t fp_step(struct fp16_ctx* c, uint16_t op1, uint16_t op2, bool rsqrt)
{
	struct fp_val v1, v2;
	uint16_t result;
	__int128 sum;
	int e;

	op1 ^= 0x8000; // FPNeg
	v1 = unpack(c, op1);
	v2 = unpack(c, op2);
	if (process_nans(c, &v1, op1, &v2, op2, &result))
		return result;
	if ((v1.type == T_INF && v2.type == T_ZERO) || (v1.type == T_ZERO && v2.type == T_INF))
		return rsqrt ? H_ONE_POINT_FIVE : H_TWO;
	if (v1.type == T_INF || v2.type == T_INF)
		return h_inf(v1.sign ^ v2.sign);
	if (v1.type == T_ZERO || v2.type == T_ZERO)
		return rsqrt ? H_ONE_POINT_FIVE : H_TWO;
	// the product's last bit is at 2^-48 to 2^10, the constant is 2 or 3: aligned to the lower of the two
	e = v1.exp + v2.exp;
	sum = (__int128) ((uint64_t) v1.mant * v2.mant);
	if (v1.sign ^ v2.sign)
		sum = -sum;
	if (e > 0)
	{
		sum <<= e;
		e = 0;
	}
	sum += (__int128) (rsqrt ? 3 : 2) << -e;
	return round16_signed(c, sum, rsqrt ? e - 1 : e, fpcr_rounding(c));
}

// FPRoundInt: rounding to an integral value in half precision; exact (FRINTX) raises Inexact.
static uint16_t fp_round_int(struct fp16_ctx* c, uint16_t op, unsigned rounding, bool exact)
{
	struct fp_val v = unpack(c, op);
	uint32_t integer, frac, half_point;
	bool up;

	if (is_nan(v.type))
		return process_nan(c, op);
	if (v.type == T_INF)
		return h_inf(v.sign);
	if (v.type == T_ZERO)
		return h_zero(v.sign);
	if (v.exp >= 0)
		return op; // integral already
	integer = v.mant >> -v.exp;
	frac = v.mant & ((1u << -v.exp) - 1);
	half_point = 1u << (-v.exp - 1);
	switch (rounding)
	{
		case ROUND_TIEEVEN: up = frac > half_point || (frac == half_point && (integer & 1)); break;
		case ROUND_POSINF: up = frac != 0 && !v.sign; break;
		case ROUND_NEGINF: up = frac != 0 && v.sign; break;
		case ROUND_TIEAWAY: up = frac >= half_point; break;
		default: up = false; break;
	}
	if (up)
		integer++;
	if (frac != 0 && exact)
		c->flags |= FPSR_IXC;
	if (integer == 0)
		return h_zero(v.sign);
	return round16(c, v.sign, integer, 0, false, ROUND_ZERO);
}

// FPToFixed: op * 2^fbits to a bits-bit integer, saturated (Invalid Operation) or rounded (Inexact).
static uint64_t fp_to_fixed(struct fp16_ctx* c, uint16_t op, unsigned fbits, bool is_unsigned, unsigned bits,
		unsigned rounding)
{
	struct fp_val v = unpack(c, op);
	unsigned __int128 magnitude, limit;
	uint64_t result;
	unsigned half = 0;
	bool rest = false, up, overflow;
	int s;

	if (is_nan(v.type))
	{
		c->flags |= FPSR_IOC;
		return 0;
	}
	if (v.type == T_ZERO)
		return 0;

	if (v.type == T_INF)
	{
		magnitude = (unsigned __int128) 1 << 100;
	}
	else
	{
		s = v.exp + (int) fbits;
		if (s >= 0)
			magnitude = (unsigned __int128) v.mant << s; // below 2^80
		else
		{
			magnitude = v.mant >> -s;
			half = (v.mant >> (-s - 1)) & 1;
			rest = (v.mant & ((1u << (-s - 1)) - 1)) != 0;
		}
	}
	switch (rounding)
	{
		case ROUND_TIEEVEN: up = half && (rest || (magnitude & 1)); break;
		case ROUND_POSINF: up = (half || rest) && !v.sign; break;
		case ROUND_NEGINF: up = (half || rest) && v.sign; break;
		case ROUND_TIEAWAY: up = half; break;
		default: up = false; break;
	}
	if (up)
		magnitude++;

	if (is_unsigned)
	{
		limit = ((unsigned __int128) 1 << bits) - 1;
		if (v.sign && magnitude != 0)
		{
			overflow = true;
			result = 0;
		}
		else if (magnitude > limit)
		{
			overflow = true;
			result = (uint64_t) limit;
		}
		else
		{
			overflow = false;
			result = (uint64_t) magnitude;
		}
	}
	else
	{
		limit = (unsigned __int128) 1 << (bits - 1);
		if (!v.sign && magnitude >= limit)
		{
			overflow = true;
			result = (uint64_t) (limit - 1);
		}
		else if (v.sign && magnitude > limit)
		{
			overflow = true;
			result = (uint64_t) -(uint64_t) limit;
		}
		else
		{
			overflow = false;
			result = v.sign ? -(uint64_t) magnitude : (uint64_t) magnitude;
		}
	}
	if (overflow)
		c->flags |= FPSR_IOC;
	else if (half || rest)
		c->flags |= FPSR_IXC;
	if (bits < 64)
		result &= (1ull << bits) - 1;
	return result;
}

// FixedToFP: a bits-bit integer / 2^fbits, rounded by FPCR
static uint16_t fixed_to_fp(struct fp16_ctx* c, uint64_t value, unsigned fbits, bool is_unsigned, unsigned bits)
{
	unsigned sign = 0;

	if (bits < 64)
	{
		value &= (1ull << bits) - 1;
		if (!is_unsigned && (value >> (bits - 1)))
			value |= ~0ull << bits;
	}
	if (!is_unsigned && (int64_t) value < 0)
	{
		sign = 1;
		value = -value;
	}
	if (value == 0)
		return 0;
	return round16(c, sign, value, -(int) fbits, false, fpcr_rounding(c));
}

// FPCompare: NZCV
static uint32_t fp_compare(struct fp16_ctx* c, uint16_t op1, uint16_t op2, bool signal_nans)
{
	struct fp_val v1 = unpack(c, op1), v2 = unpack(c, op2);
	int cmp;

	if (is_nan(v1.type) || is_nan(v2.type))
	{
		if (v1.type == T_SNAN || v2.type == T_SNAN || signal_nans)
			c->flags |= FPSR_IOC;
		return 0x30000000u;
	}
	cmp = compare_values(&v1, &v2);
	return cmp == 0 ? 0x60000000u : cmp < 0 ? 0x80000000u : 0x20000000u;
}

enum compare_op
{
	CMP_EQ,
	CMP_GE,
	CMP_GT,
};

// FPCompareEQ (quiet), FPCompareGE and FPCompareGT (signalling)
static bool fp_compare_op(struct fp16_ctx* c, uint16_t op1, uint16_t op2, enum compare_op op)
{
	struct fp_val v1 = unpack(c, op1), v2 = unpack(c, op2);
	int cmp;

	if (is_nan(v1.type) || is_nan(v2.type))
	{
		if (v1.type == T_SNAN || v2.type == T_SNAN || op != CMP_EQ)
			c->flags |= FPSR_IOC;
		return false;
	}
	cmp = compare_values(&v1, &v2);
	return op == CMP_EQ ? cmp == 0 : op == CMP_GE ? cmp >= 0 : cmp > 0;
}

static uint32_t recip_estimate(uint32_t a)
{
	uint32_t b;

	a = a * 2 + 1;
	b = (1u << 19) / a;
	return (b + 1) / 2;
}

static uint32_t recip_sqrt_estimate(uint32_t a)
{
	uint32_t b = 512;

	if (a < 256)
		a = a * 2 + 1;
	else
	{
		a = (a >> 1) << 1;
		a = (a + 1) * 2;
	}
	while ((uint64_t) a * (b + 1) * (b + 1) < (1u << 28))
		b++;
	return (b + 1) / 2;
}

// FPRecipEstimate for N = 16
static uint16_t fp_recip_estimate(struct fp16_ctx* c, uint16_t op)
{
	struct fp_val v = unpack(c, op);
	uint64_t fraction;
	int exp, result_exp;
	uint32_t estimate;
	bool overflow_to_inf;

	if (is_nan(v.type))
		return process_nan(c, op);
	if (v.type == T_INF)
		return h_zero(v.sign);
	if (v.type == T_ZERO)
	{
		c->flags |= FPSR_DZC;
		return h_inf(v.sign);
	}
	// |value| < 2^-16: the denormals below 0x0100
	if ((op & 0x7fff) < 0x0100)
	{
		switch (fpcr_rounding(c))
		{
			case ROUND_TIEEVEN: overflow_to_inf = true; break;
			case ROUND_POSINF: overflow_to_inf = !v.sign; break;
			case ROUND_NEGINF: overflow_to_inf = v.sign; break;
			default: overflow_to_inf = false; break;
		}
		c->flags |= FPSR_OFC | FPSR_IXC;
		return overflow_to_inf ? h_inf(v.sign) : (uint16_t) ((v.sign << 15) | H_MAX_NORMAL);
	}
	// |value| >= 2^14 under FZ16: the result would be denormal
	if ((c->fpcr & FPCR_FZ16) && (op & 0x7fff) >= 0x7400)
	{
		c->flags |= FPSR_UFC;
		return h_zero(v.sign);
	}
	fraction = (uint64_t) (op & 0x3ff) << 42;
	exp = (op >> 10) & 0x1f;
	if (exp == 0)
	{
		if (!(fraction & (1ull << 51)))
		{
			exp = -1;
			fraction = (fraction << 2) & ((1ull << 52) - 1);
		}
		else
			fraction = (fraction << 1) & ((1ull << 52) - 1);
	}
	result_exp = 29 - exp;
	estimate = recip_estimate(0x100 | (uint32_t) (fraction >> 44));
	fraction = (uint64_t) (estimate & 0xff) << 44;
	if (result_exp == 0)
		fraction = (1ull << 51) | (fraction >> 1);
	else if (result_exp == -1)
	{
		fraction = (1ull << 50) | (fraction >> 2);
		result_exp = 0;
	}
	return (uint16_t) ((v.sign << 15) | (((unsigned) result_exp & 0x1f) << 10) | (unsigned) (fraction >> 42));
}

// FPRSqrtEstimate for N = 16
static uint16_t fp_rsqrt_estimate(struct fp16_ctx* c, uint16_t op)
{
	struct fp_val v = unpack(c, op);
	uint64_t fraction;
	int exp, result_exp;
	uint32_t scaled, estimate;

	if (is_nan(v.type))
		return process_nan(c, op);
	if (v.type == T_ZERO)
	{
		c->flags |= FPSR_DZC;
		return h_inf(v.sign);
	}
	if (v.sign)
		return default_nan(c, FPSR_IOC);
	if (v.type == T_INF)
		return 0;
	fraction = (uint64_t) (op & 0x3ff) << 42;
	exp = (op >> 10) & 0x1f;
	if (exp == 0)
	{
		while (!(fraction & (1ull << 51)))
		{
			fraction <<= 1;
			exp--;
		}
		fraction = (fraction << 1) & ((1ull << 52) - 1);
	}
	// even exponent: '1':fraction<51:44> (0.5 to 1); odd: '01':fraction<51:45> (0.25 to 0.5)
	if (!(exp & 1))
		scaled = 0x100 | (uint32_t) (fraction >> 44);
	else
		scaled = 0x80 | (uint32_t) (fraction >> 45);
	result_exp = (44 - exp) / 2; // 44 - exp is positive: DIV
	estimate = recip_sqrt_estimate(scaled);
	return (uint16_t) ((((unsigned) result_exp & 0x1f) << 10) | ((estimate & 0xff) << 2));
}

// FPRecpX for N = 16
static uint16_t fp_recpx(struct fp16_ctx* c, uint16_t op)
{
	struct fp_val v = unpack(c, op);
	unsigned exp = (op >> 10) & 0x1f;

	if (is_nan(v.type))
		return process_nan(c, op);
	return (uint16_t) ((v.sign << 15) | ((exp == 0 ? 0x1e : (~exp & 0x1f)) << 10));
}

// ---- operations, as the decoders name them ---------------------------------------------------------------------

enum binop
{
	OP_NONE = 0,
	OP_FADD,
	OP_FSUB,
	OP_FMUL,
	OP_FDIV,
	OP_FMAX,
	OP_FMIN,
	OP_FMAXNM,
	OP_FMINNM,
	OP_FNMUL,
	OP_FMULX,
	OP_FMLA,
	OP_FMLS,
	OP_FCMEQ,
	OP_FCMGE,
	OP_FCMGT,
	OP_FACGE,
	OP_FACGT,
	OP_FABD,
	OP_FRECPS,
	OP_FRSQRTS,
};

static uint16_t do_binop(struct fp16_ctx* c, enum binop op, uint16_t a, uint16_t b, uint16_t d)
{
	switch (op)
	{
		case OP_FADD: return fp_add(c, a, b, false);
		case OP_FSUB: return fp_add(c, a, b, true);
		case OP_FMUL: return fp_mul(c, a, b, false);
		case OP_FDIV: return fp_div(c, a, b);
		case OP_FMAX: return fp_maxmin(c, a, b, true, false);
		case OP_FMIN: return fp_maxmin(c, a, b, false, false);
		case OP_FMAXNM: return fp_maxmin(c, a, b, true, true);
		case OP_FMINNM: return fp_maxmin(c, a, b, false, true);
		case OP_FNMUL: return fp_mul(c, a, b, false) ^ 0x8000;
		case OP_FMULX: return fp_mul(c, a, b, true);
		case OP_FMLA: return fp_muladd(c, d, a, b);
		case OP_FMLS: return fp_muladd(c, d, a ^ 0x8000, b);
		case OP_FCMEQ: return fp_compare_op(c, a, b, CMP_EQ) ? 0xffff : 0;
		case OP_FCMGE: return fp_compare_op(c, a, b, CMP_GE) ? 0xffff : 0;
		case OP_FCMGT: return fp_compare_op(c, a, b, CMP_GT) ? 0xffff : 0;
		case OP_FACGE: return fp_compare_op(c, a & 0x7fff, b & 0x7fff, CMP_GE) ? 0xffff : 0;
		case OP_FACGT: return fp_compare_op(c, a & 0x7fff, b & 0x7fff, CMP_GT) ? 0xffff : 0;
		case OP_FABD: return fp_add(c, a, b, true) & 0x7fff;
		case OP_FRECPS: return fp_step(c, a, b, false);
		case OP_FRSQRTS: return fp_step(c, a, b, true);
		default: return 0;
	}
}

enum unop
{
	UOP_NONE = 0,
	UOP_FMOV,
	UOP_FABS,
	UOP_FNEG,
	UOP_FSQRT,
	UOP_FRINTN,
	UOP_FRINTP,
	UOP_FRINTM,
	UOP_FRINTZ,
	UOP_FRINTA,
	UOP_FRINTX,
	UOP_FRINTI,
	UOP_FCVTNS,
	UOP_FCVTNU,
	UOP_FCVTPS,
	UOP_FCVTPU,
	UOP_FCVTMS,
	UOP_FCVTMU,
	UOP_FCVTZS,
	UOP_FCVTZU,
	UOP_FCVTAS,
	UOP_FCVTAU,
	UOP_SCVTF,
	UOP_UCVTF,
	UOP_FCMGT0,
	UOP_FCMEQ0,
	UOP_FCMLT0,
	UOP_FCMGE0,
	UOP_FCMLE0,
	UOP_FRECPE,
	UOP_FRSQRTE,
	UOP_FRECPX,
};

// a half-precision lane in, a lane out (conversions to and from 16-bit integers)
static uint16_t do_unop(struct fp16_ctx* c, enum unop op, uint16_t a)
{
	switch (op)
	{
		case UOP_FMOV: return a;
		case UOP_FABS: return a & 0x7fff;
		case UOP_FNEG: return a ^ 0x8000;
		case UOP_FSQRT: return fp_sqrt(c, a);
		case UOP_FRINTN: return fp_round_int(c, a, ROUND_TIEEVEN, false);
		case UOP_FRINTP: return fp_round_int(c, a, ROUND_POSINF, false);
		case UOP_FRINTM: return fp_round_int(c, a, ROUND_NEGINF, false);
		case UOP_FRINTZ: return fp_round_int(c, a, ROUND_ZERO, false);
		case UOP_FRINTA: return fp_round_int(c, a, ROUND_TIEAWAY, false);
		case UOP_FRINTX: return fp_round_int(c, a, fpcr_rounding(c), true);
		case UOP_FRINTI: return fp_round_int(c, a, fpcr_rounding(c), false);
		case UOP_FCVTNS: return (uint16_t) fp_to_fixed(c, a, 0, false, 16, ROUND_TIEEVEN);
		case UOP_FCVTNU: return (uint16_t) fp_to_fixed(c, a, 0, true, 16, ROUND_TIEEVEN);
		case UOP_FCVTPS: return (uint16_t) fp_to_fixed(c, a, 0, false, 16, ROUND_POSINF);
		case UOP_FCVTPU: return (uint16_t) fp_to_fixed(c, a, 0, true, 16, ROUND_POSINF);
		case UOP_FCVTMS: return (uint16_t) fp_to_fixed(c, a, 0, false, 16, ROUND_NEGINF);
		case UOP_FCVTMU: return (uint16_t) fp_to_fixed(c, a, 0, true, 16, ROUND_NEGINF);
		case UOP_FCVTZS: return (uint16_t) fp_to_fixed(c, a, 0, false, 16, ROUND_ZERO);
		case UOP_FCVTZU: return (uint16_t) fp_to_fixed(c, a, 0, true, 16, ROUND_ZERO);
		case UOP_FCVTAS: return (uint16_t) fp_to_fixed(c, a, 0, false, 16, ROUND_TIEAWAY);
		case UOP_FCVTAU: return (uint16_t) fp_to_fixed(c, a, 0, true, 16, ROUND_TIEAWAY);
		case UOP_SCVTF: return fixed_to_fp(c, a, 0, false, 16);
		case UOP_UCVTF: return fixed_to_fp(c, a, 0, true, 16);
		case UOP_FCMGT0: return fp_compare_op(c, a, 0, CMP_GT) ? 0xffff : 0;
		case UOP_FCMEQ0: return fp_compare_op(c, a, 0, CMP_EQ) ? 0xffff : 0;
		case UOP_FCMLT0: return fp_compare_op(c, 0, a, CMP_GT) ? 0xffff : 0;
		case UOP_FCMGE0: return fp_compare_op(c, a, 0, CMP_GE) ? 0xffff : 0;
		case UOP_FCMLE0: return fp_compare_op(c, 0, a, CMP_GE) ? 0xffff : 0;
		case UOP_FRECPE: return fp_recip_estimate(c, a);
		case UOP_FRSQRTE: return fp_rsqrt_estimate(c, a);
		case UOP_FRECPX: return fp_recpx(c, a);
		default: return 0;
	}
}

// ---- registers -------------------------------------------------------------------------------------------------

union vreg
{
	__uint128_t q;
	uint64_t d[2];
	uint16_t h[8];
};

static union vreg get_v(struct arm64_insn_state* state, unsigned n)
{
	union vreg v;
	v.q = state->fpsimd->vregs[n];
	return v;
}

static void set_v(struct arm64_insn_state* state, unsigned n, union vreg v)
{
	state->fpsimd->vregs[n] = v.q;
}

// Writes Hd, zeroing the rest of Vd.
static void set_h(struct arm64_insn_state* state, unsigned n, uint16_t value)
{
	state->fpsimd->vregs[n] = value;
}

static uint16_t get_h(struct arm64_insn_state* state, unsigned n)
{
	return (uint16_t) state->fpsimd->vregs[n];
}

static struct fp16_ctx ctx_begin(const struct arm64_insn_state* state)
{
	struct fp16_ctx c = { .fpcr = state->fpsimd->fpcr, .flags = 0 };
	return c;
}

static bool finish(struct arm64_insn_state* state, const struct fp16_ctx* c)
{
	state->fpsimd->fpsr |= c->flags;
	state->regs->pc += 4;
	return true;
}

static unsigned rd_of(uint32_t insn) { return insn & 0x1f; }
static unsigned rn_of(uint32_t insn) { return (insn >> 5) & 0x1f; }
static unsigned rm_of(uint32_t insn) { return (insn >> 16) & 0x1f; }

// ConditionHolds
static bool condition_holds(uint32_t nzcv, unsigned cond)
{
	bool n = nzcv >> 31, z = (nzcv >> 30) & 1, c = (nzcv >> 29) & 1, v = (nzcv >> 28) & 1;
	bool result;

	switch (cond >> 1)
	{
		case 0: result = z; break;
		case 1: result = c; break;
		case 2: result = n; break;
		case 3: result = v; break;
		case 4: result = c && !z; break;
		case 5: result = n == v; break;
		case 6: result = n == v && !z; break;
		default: result = true; break;
	}
	if ((cond & 1) && cond != 0xf)
		result = !result;
	return result;
}

// ---- Armv8.0 encoders for the replacements -----------------------------------------------------------------------

// DUP Hd, Vn.H[0] (MOV Hd, Vn.H[0]): zeroes the rest of Vd
static uint32_t enc_dup_h(unsigned rd, unsigned rn) { return 0x5e020400u | (rn << 5) | rd; }

// UMOV Wd, Vn.H[0]
static uint32_t enc_umov_h(unsigned rd, unsigned rn) { return 0x0e023c00u | (rn << 5) | rd; }

// FMOV Sd, Wn
static uint32_t enc_fmov_s_w(unsigned rd, unsigned rn) { return 0x1e270000u | (rn << 5) | rd; }

// INS Vd.H[1], WZR
static uint32_t enc_ins_h1_wzr(unsigned rd) { return 0x4e061fe0u | rd; }

// FMOV Sd, Sn
static uint32_t enc_fmov_s(unsigned rd, unsigned rn) { return 0x1e204000u | (rn << 5) | rd; }

// FCSEL Sd, Sn, Sm, cond
static uint32_t enc_fcsel_s(unsigned rd, unsigned rn, unsigned rm, unsigned cond)
{
	return 0x1e200c00u | (rm << 16) | (cond << 12) | (rn << 5) | rd;
}

// MOVI/ORR/BIC (vector, immediate) with a 16-bit (cmode 10x0/10x1) or 32-bit (cmode 0xx0/0xx1) lane, imm8 abcdefgh
static uint32_t enc_mod_imm(bool q, unsigned op, unsigned cmode, unsigned imm8, unsigned rd)
{
	return 0x0f000400u | ((unsigned) q << 30) | (op << 29) | ((imm8 >> 5) << 16) | (cmode << 12) |
			((imm8 & 0x1f) << 5) | rd;
}

// ORR Vd.<8B|16B>, Vn, Vn (MOV)
static uint32_t enc_mov_v(bool q, unsigned rd, unsigned rn)
{
	return 0x0ea01c00u | ((unsigned) q << 30) | (rn << 16) | (rn << 5) | rd;
}

// EOR Vd.<8B|16B>, Vn, Vm
static uint32_t enc_eor_v(bool q, unsigned rd, unsigned rn, unsigned rm)
{
	return 0x2e201c00u | ((unsigned) q << 30) | (rm << 16) | (rn << 5) | rd;
}

// SHL Dd, Dn, #48 / USHR Dd, Dn, #48 / FNEG Dd, Dn
static uint32_t enc_shl_d48(unsigned rd, unsigned rn) { return 0x5f705400u | (rn << 5) | rd; }
static uint32_t enc_ushr_d48(unsigned rd, unsigned rn) { return 0x7f500400u | (rn << 5) | rd; }
static uint32_t enc_fneg_d(unsigned rd, unsigned rn) { return 0x1e614000u | (rn << 5) | rd; }

// VFPExpandImm for half: imm8 abcdefgh is a:NOT(b):bb:cdefgh:000000
static uint16_t expand_imm_h(unsigned imm8)
{
	unsigned a = (imm8 >> 7) & 1, b = (imm8 >> 6) & 1;
	return (uint16_t) ((a << 15) | ((b ^ 1) << 14) | (b ? 0x3000 : 0) | ((imm8 & 0x3f) << 6));
}

// ---- scalar floating-point (ftype 11) --------------------------------------------------------------------------
// M 0 S 11110 11 1 opcode 10000 Rn Rd: data-processing (1 source)

static enum unop scalar_1src_op(uint32_t insn)
{
	static const enum unop ops[16] = {
		UOP_FMOV, UOP_FABS, UOP_FNEG, UOP_FSQRT, UOP_NONE, UOP_NONE, UOP_NONE, UOP_NONE,
		UOP_FRINTN, UOP_FRINTP, UOP_FRINTM, UOP_FRINTZ, UOP_FRINTA, UOP_NONE, UOP_FRINTX, UOP_FRINTI,
	};
	return ops[arm64_insn_bits(insn, 15, 4)];
}

static bool scalar_1src_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;
	enum unop op = scalar_1src_op(insn);

	if (state->fpsimd == NULL || op == UOP_NONE)
		return false;
	c = ctx_begin(state);
	set_h(state, rd_of(insn), do_unop(&c, op, get_h(state, rn_of(insn))));
	return finish(state, &c);
}

static bool scalar_1src_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned rd = rd_of(insn), rn = rn_of(insn);

	switch (scalar_1src_op(insn))
	{
		case UOP_FMOV:
			arm64_insn_emit(seq, enc_dup_h(rd, rn));
			return true;
		case UOP_FABS:
			// BIC Vd.4H, #0x80, LSL #8 clears the sign bit (the other lanes are zero)
			arm64_insn_emit(seq, enc_dup_h(rd, rn));
			arm64_insn_emit(seq, enc_mod_imm(false, 1, 0xb, 0x80, rd));
			return true;
		case UOP_FNEG:
			// the sign bit to bit 63, flipped by FNEG (double), which raises nothing and leaves NaNs as they are
			arm64_insn_emit(seq, enc_shl_d48(rd, rn));
			arm64_insn_emit(seq, enc_fneg_d(rd, rd));
			arm64_insn_emit(seq, enc_ushr_d48(rd, rd));
			return true;
		default:
			return false;
	}
}

// M 0 S 11110 11 1 Rm opcode 10 Rn Rd: data-processing (2 source)
static bool scalar_2src_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	static const enum binop ops[16] = {
		OP_FMUL, OP_FDIV, OP_FADD, OP_FSUB, OP_FMAX, OP_FMIN, OP_FMAXNM, OP_FMINNM, OP_FNMUL,
	};
	struct fp16_ctx c;
	enum binop op = ops[arm64_insn_bits(insn, 12, 4)];

	if (state->fpsimd == NULL || op == OP_NONE)
		return false;
	c = ctx_begin(state);
	set_h(state, rd_of(insn), do_binop(&c, op, get_h(state, rn_of(insn)), get_h(state, rm_of(insn)), 0));
	return finish(state, &c);
}

// M 0 S 11111 11 o1 Rm o0 Ra Rn Rd: data-processing (3 source)
//   FMADD Ra + Rn * Rm, FMSUB Ra - Rn * Rm, FNMADD -Ra - Rn * Rm, FNMSUB -Ra + Rn * Rm
static bool scalar_3src_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;
	bool o1 = arm64_insn_bits(insn, 21, 1), o0 = arm64_insn_bits(insn, 15, 1);
	uint16_t a, n, m;

	if (state->fpsimd == NULL)
		return false;
	c = ctx_begin(state);
	a = get_h(state, arm64_insn_bits(insn, 10, 5));
	n = get_h(state, rn_of(insn));
	m = get_h(state, rm_of(insn));
	if (o1)
		a ^= 0x8000;
	if (o0 != o1)
		n ^= 0x8000;
	set_h(state, rd_of(insn), fp_muladd(&c, a, n, m));
	return finish(state, &c);
}

// M 0 S 11110 11 1 Rm 00 1000 Rn opcode2: FCMP (opcode2 00000, 01000 with zero), FCMPE (10000, 11000)
static bool scalar_cmp_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;
	bool zero = arm64_insn_bits(insn, 3, 1), signal = arm64_insn_bits(insn, 4, 1);

	if (state->fpsimd == NULL)
		return false;
	c = ctx_begin(state);
	arm64_insn_set_nzcv(state, fp_compare(&c, get_h(state, rn_of(insn)), zero ? 0 : get_h(state, rm_of(insn)),
			signal));
	return finish(state, &c);
}

// M 0 S 11110 11 1 Rm cond 01 Rn op nzcv: FCCMP (op 0), FCCMPE (op 1)
static bool scalar_ccmp_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;

	if (state->fpsimd == NULL)
		return false;
	c = ctx_begin(state);
	if (condition_holds(arm64_insn_nzcv(state), arm64_insn_bits(insn, 12, 4)))
		arm64_insn_set_nzcv(state, fp_compare(&c, get_h(state, rn_of(insn)), get_h(state, rm_of(insn)),
				arm64_insn_bits(insn, 4, 1)));
	else
		arm64_insn_set_nzcv(state, arm64_insn_bits(insn, 0, 4) << 28);
	return finish(state, &c);
}

// M 0 S 11110 11 1 Rm cond 11 Rn Rd: FCSEL
static bool scalar_csel_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;
	bool holds;

	if (state->fpsimd == NULL)
		return false;
	c = ctx_begin(state);
	holds = condition_holds(arm64_insn_nzcv(state), arm64_insn_bits(insn, 12, 4));
	set_h(state, rd_of(insn), get_h(state, holds ? rn_of(insn) : rm_of(insn)));
	return finish(state, &c);
}

static bool scalar_csel_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned rd = rd_of(insn);

	// FCSEL (single) copies the chosen register's low 32 bits and raises nothing; then the upper half goes
	arm64_insn_emit(seq, enc_fcsel_s(rd, rn_of(insn), rm_of(insn), arm64_insn_bits(insn, 12, 4)));
	arm64_insn_emit(seq, enc_ins_h1_wzr(rd));
	return true;
}

// M 0 S 11110 11 1 imm8 100 00000 Rd: FMOV (scalar, immediate)
static bool scalar_imm_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;
	set_h(state, rd_of(insn), expand_imm_h(arm64_insn_bits(insn, 13, 8)));
	state->regs->pc += 4;
	return true;
}

static bool scalar_imm_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned rd = rd_of(insn);
	uint16_t value = expand_imm_h(arm64_insn_bits(insn, 13, 8));

	// MOVI Vd.2S, #high, LSL #8; ORR Vd.2S, #low; FMOV Sd, Sd (which zeroes S lane 1)
	arm64_insn_emit(seq, enc_mod_imm(false, 0, 0x2, value >> 8, rd));
	if (value & 0xff)
		arm64_insn_emit(seq, enc_mod_imm(false, 0, 0x1, value & 0xff, rd));
	arm64_insn_emit(seq, enc_fmov_s(rd, rd));
	return true;
}

// sf 0 S 11110 11 1 rmode opcode 000000 Rn Rd: conversion between half and integer, FMOV to and from general
static bool scalar_int_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;
	bool sf = arm64_insn_bits(insn, 31, 1);
	unsigned bits = sf ? 64 : 32;
	unsigned rmode = arm64_insn_bits(insn, 19, 2), opcode = arm64_insn_bits(insn, 16, 3);
	unsigned rd = rd_of(insn), rn = rn_of(insn);
	static const unsigned modes[4] = { ROUND_TIEEVEN, ROUND_POSINF, ROUND_NEGINF, ROUND_ZERO };
	unsigned rounding = modes[rmode];

	if (state->fpsimd == NULL)
		return false;
	c = ctx_begin(state);
	if (rmode == 0 && (opcode & 6) == 4)
		rounding = ROUND_TIEAWAY; // FCVTAS, FCVTAU
	if (rmode == 0 && opcode == 6)
		arm64_insn_set_xreg(state, rd, get_h(state, rn)); // FMOV Wd/Xd, Hn
	else if (rmode == 0 && opcode == 7)
		set_h(state, rd, (uint16_t) arm64_insn_xreg(state, rn)); // FMOV Hd, Wn/Xn
	else if (rmode == 0 && (opcode & 6) == 2)
		set_h(state, rd, fixed_to_fp(&c, arm64_insn_xreg(state, rn), 0, opcode & 1, bits)); // SCVTF, UCVTF
	else if ((rmode == 0 && (opcode & 6) != 6) || (rmode != 0 && opcode < 2))
		arm64_insn_set_xreg(state, rd, fp_to_fixed(&c, get_h(state, rn), 0, opcode & 1, bits, rounding));
	else
		return false;
	return finish(state, &c);
}

static bool scalar_int_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned rmode = arm64_insn_bits(insn, 19, 2), opcode = arm64_insn_bits(insn, 16, 3);
	unsigned rd = rd_of(insn), rn = rn_of(insn);

	if (rmode == 0 && opcode == 6)
	{
		// UMOV Wd, Vn.H[0] zero-extends to Xd as well
		arm64_insn_emit(seq, enc_umov_h(rd, rn));
		return true;
	}
	if (rmode == 0 && opcode == 7)
	{
		arm64_insn_emit(seq, enc_fmov_s_w(rd, rn));
		arm64_insn_emit(seq, enc_ins_h1_wzr(rd));
		return true;
	}
	return false;
}

// sf 0 S 11110 11 0 rmode opcode scale Rn Rd: conversion between half and fixed-point (fbits 64 - scale)
static bool scalar_fixed_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;
	unsigned bits = arm64_insn_bits(insn, 31, 1) ? 64 : 32;
	unsigned opcode = arm64_insn_bits(insn, 16, 3);
	unsigned fbits = 64 - arm64_insn_bits(insn, 10, 6);
	unsigned rd = rd_of(insn), rn = rn_of(insn);

	if (state->fpsimd == NULL)
		return false;
	c = ctx_begin(state);
	if (opcode & 2)
		set_h(state, rd, fixed_to_fp(&c, arm64_insn_xreg(state, rn), fbits, opcode & 1, bits));
	else
		arm64_insn_set_xreg(state, rd, fp_to_fixed(&c, get_h(state, rn), fbits, opcode & 1, bits, ROUND_ZERO));
	return finish(state, &c);
}

// ---- AdvSIMD, scalar and vector --------------------------------------------------------------------------------

// three same (FP16): index U:a:opcode. pairwise: the vector pairwise forms
static enum binop three_same_op(uint32_t insn, bool* pairwise)
{
	static const enum binop ops[32] = {
		// U 0, a 0
		OP_FMAXNM, OP_FMLA, OP_FADD, OP_FMULX, OP_FCMEQ, OP_NONE, OP_FMAX, OP_FRECPS,
		// U 0, a 1
		OP_FMINNM, OP_FMLS, OP_FSUB, OP_NONE, OP_NONE, OP_NONE, OP_FMIN, OP_FRSQRTS,
		// U 1, a 0 (FMAXNMP, FADDP, FMAXP pairwise)
		OP_FMAXNM, OP_NONE, OP_FADD, OP_FMUL, OP_FCMGE, OP_FACGE, OP_FMAX, OP_FDIV,
		// U 1, a 1 (FMINNMP, FMINP pairwise)
		OP_FMINNM, OP_NONE, OP_FABD, OP_NONE, OP_FCMGT, OP_FACGT, OP_FMIN, OP_NONE,
	};
	unsigned index = (arm64_insn_bits(insn, 29, 1) << 4) | (arm64_insn_bits(insn, 23, 1) << 3) |
			arm64_insn_bits(insn, 11, 3);
	// FMAXNMP/FMINNMP (opcode 000), FADDP (a 0, opcode 010), FMAXP/FMINP (opcode 110)
	*pairwise = (index & 0x10) && ((index & 7) == 0 || (index & 7) == 6 || index == 0x12);
	return ops[index];
}

// 01 U 11110 a 10 Rm 00 opcode 1 Rn Rd: scalar three same (FMULX, FCMEQ, FRECPS, FRSQRTS, FCMGE, FACGE, FABD,
// FCMGT, FACGT)
static bool simd_scalar_3same_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;
	bool pairwise;
	enum binop op = three_same_op(insn, &pairwise);

	if (state->fpsimd == NULL || op == OP_NONE || pairwise || op == OP_FMLA || op == OP_FMLS)
		return false;
	c = ctx_begin(state);
	set_h(state, rd_of(insn), do_binop(&c, op, get_h(state, rn_of(insn)), get_h(state, rm_of(insn)), 0));
	return finish(state, &c);
}

// 0 Q U 01110 a 10 Rm 00 opcode 1 Rn Rd: vector three same
static bool simd_vector_3same_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;
	bool pairwise;
	enum binop op = three_same_op(insn, &pairwise);
	unsigned lanes = arm64_insn_bits(insn, 30, 1) ? 8 : 4;
	union vreg n, m, d, r;

	if (state->fpsimd == NULL || op == OP_NONE)
		return false;
	c = ctx_begin(state);
	n = get_v(state, rn_of(insn));
	m = get_v(state, rm_of(insn));
	d = get_v(state, rd_of(insn));
	r.q = 0;
	for (unsigned i = 0; i < lanes; i++)
	{
		if (pairwise)
		{
			// pairs of the concatenation Vm:Vn
			const union vreg* src = 2 * i < lanes ? &n : &m;
			unsigned j = (2 * i) % lanes;
			r.h[i] = do_binop(&c, op, src->h[j], src->h[j + 1], 0);
		}
		else
			r.h[i] = do_binop(&c, op, n.h[i], m.h[i], d.h[i]);
	}
	set_v(state, rd_of(insn), r);
	return finish(state, &c);
}

// two-register misc (FP16): index U:a:opcode
static enum unop two_misc_op(uint32_t insn, bool scalar)
{
	unsigned u = arm64_insn_bits(insn, 29, 1), a = arm64_insn_bits(insn, 23, 1), opcode = arm64_insn_bits(insn, 12, 5);
	enum unop op = UOP_NONE;

	switch ((u << 6) | (a << 5) | opcode)
	{
		case 0x18: op = UOP_FRINTN; break;
		case 0x19: op = UOP_FRINTM; break;
		case 0x1a: op = UOP_FCVTNS; break;
		case 0x1b: op = UOP_FCVTMS; break;
		case 0x1c: op = UOP_FCVTAS; break;
		case 0x1d: op = UOP_SCVTF; break;
		case 0x2c: op = UOP_FCMGT0; break;
		case 0x2d: op = UOP_FCMEQ0; break;
		case 0x2e: op = UOP_FCMLT0; break;
		case 0x2f: op = UOP_FABS; break;
		case 0x38: op = UOP_FRINTP; break;
		case 0x39: op = UOP_FRINTZ; break;
		case 0x3a: op = UOP_FCVTPS; break;
		case 0x3b: op = UOP_FCVTZS; break;
		case 0x3d: op = UOP_FRECPE; break;
		case 0x3f: op = UOP_FRECPX; break;
		case 0x58: op = UOP_FRINTA; break;
		case 0x59: op = UOP_FRINTX; break;
		case 0x5a: op = UOP_FCVTNU; break;
		case 0x5b: op = UOP_FCVTMU; break;
		case 0x5c: op = UOP_FCVTAU; break;
		case 0x5d: op = UOP_UCVTF; break;
		case 0x6c: op = UOP_FCMGE0; break;
		case 0x6d: op = UOP_FCMLE0; break;
		case 0x6f: op = UOP_FNEG; break;
		case 0x79: op = UOP_FRINTI; break;
		case 0x7a: op = UOP_FCVTPU; break;
		case 0x7b: op = UOP_FCVTZU; break;
		case 0x7d: op = UOP_FRSQRTE; break;
		case 0x7f: op = UOP_FSQRT; break;
	}
	// the scalar forms have no FRINT*, FABS, FNEG or FSQRT, the vector forms no FRECPX
	if (scalar ? (op == UOP_FRINTN || op == UOP_FRINTM || op == UOP_FRINTP || op == UOP_FRINTZ || op == UOP_FRINTA ||
			op == UOP_FRINTX || op == UOP_FRINTI || op == UOP_FABS || op == UOP_FNEG || op == UOP_FSQRT) :
			op == UOP_FRECPX)
		return UOP_NONE;
	return op;
}

// 01 U 11110 a 111100 opcode 10 Rn Rd: scalar two-register misc
static bool simd_scalar_2misc_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;
	enum unop op = two_misc_op(insn, true);

	if (state->fpsimd == NULL || op == UOP_NONE)
		return false;
	c = ctx_begin(state);
	set_h(state, rd_of(insn), do_unop(&c, op, get_h(state, rn_of(insn))));
	return finish(state, &c);
}

// 0 Q U 01110 a 111100 opcode 10 Rn Rd: vector two-register misc
static bool simd_vector_2misc_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;
	enum unop op = two_misc_op(insn, false);
	unsigned lanes = arm64_insn_bits(insn, 30, 1) ? 8 : 4;
	union vreg n, r;

	if (state->fpsimd == NULL || op == UOP_NONE)
		return false;
	c = ctx_begin(state);
	n = get_v(state, rn_of(insn));
	r.q = 0;
	for (unsigned i = 0; i < lanes; i++)
		r.h[i] = do_unop(&c, op, n.h[i]);
	set_v(state, rd_of(insn), r);
	return finish(state, &c);
}

static bool simd_vector_2misc_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	bool q = arm64_insn_bits(insn, 30, 1);
	unsigned rd = rd_of(insn), rn = rn_of(insn);
	unsigned scratch;

	switch (two_misc_op(insn, false))
	{
		case UOP_FABS:
			// MOV Vd, Vn; BIC Vd.<4H|8H>, #0x80, LSL #8
			arm64_insn_emit(seq, enc_mov_v(q, rd, rn));
			arm64_insn_emit(seq, enc_mod_imm(q, 1, 0xb, 0x80, rd));
			return true;
		case UOP_FNEG:
			// EOR with 0x8000 in every lane, from a saved scratch register
			scratch = arm64_insn_scratch_v((1u << rd) | (1u << rn));
			arm64_insn_save_v(seq, 0, 1u << scratch, false);
			arm64_insn_emit(seq, enc_mod_imm(q, 0, 0xa, 0x80, scratch));
			arm64_insn_emit(seq, enc_eor_v(q, rd, rn, scratch));
			arm64_insn_restore(seq);
			return true;
		default:
			return false;
	}
}

// 01 0 11110 size 11000 opcode 10 Rn Rd: scalar pairwise on Vn.2H (FMAXNMP, FADDP, FMAXP with size 00, FMINNMP,
// FMINP with size 10)
static bool simd_scalar_pairwise_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;
	unsigned opcode = arm64_insn_bits(insn, 12, 5);
	bool min = arm64_insn_bits(insn, 23, 1);
	enum binop op;
	union vreg n;

	if (state->fpsimd == NULL)
		return false;
	switch (opcode)
	{
		case 0x0c: op = min ? OP_FMINNM : OP_FMAXNM; break;
		case 0x0d: op = min ? OP_NONE : OP_FADD; break;
		case 0x0f: op = min ? OP_FMIN : OP_FMAX; break;
		default: op = OP_NONE; break;
	}
	if (op == OP_NONE)
		return false;
	c = ctx_begin(state);
	n = get_v(state, rn_of(insn));
	set_h(state, rd_of(insn), do_binop(&c, op, n.h[0], n.h[1], 0));
	return finish(state, &c);
}

// Reduce(): halves combined recursively, low half first
static uint16_t reduce(struct fp16_ctx* c, enum binop op, const uint16_t* lanes, unsigned count)
{
	uint16_t lo, hi;

	if (count == 1)
		return lanes[0];
	lo = reduce(c, op, lanes, count / 2);
	hi = reduce(c, op, lanes + count / 2, count / 2);
	return do_binop(c, op, lo, hi, 0);
}

// 0 Q 0 01110 a 0 11000 opcode 10 Rn Rd: across lanes (FMAXNMV, FMAXV with a 0, FMINNMV, FMINV with a 1)
static bool simd_across_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;
	unsigned opcode = arm64_insn_bits(insn, 12, 5);
	bool min = arm64_insn_bits(insn, 23, 1);
	unsigned lanes = arm64_insn_bits(insn, 30, 1) ? 8 : 4;
	enum binop op;
	union vreg n;

	if (state->fpsimd == NULL || (opcode != 0x0c && opcode != 0x0f))
		return false;
	op = opcode == 0x0c ? (min ? OP_FMINNM : OP_FMAXNM) : (min ? OP_FMIN : OP_FMAX);
	c = ctx_begin(state);
	n = get_v(state, rn_of(insn));
	set_h(state, rd_of(insn), reduce(&c, op, n.h, lanes));
	return finish(state, &c);
}

// by element (size 00): opcode 0001 FMLA, 0101 FMLS, 1001 FMUL (U 0) or FMULX (U 1); Vm is V0-V15, index H:L:M
static enum binop by_element_op(uint32_t insn, unsigned* rm, unsigned* index)
{
	unsigned opcode = arm64_insn_bits(insn, 12, 4);
	bool u = arm64_insn_bits(insn, 29, 1);

	*rm = arm64_insn_bits(insn, 16, 4);
	*index = (arm64_insn_bits(insn, 11, 1) << 2) | (arm64_insn_bits(insn, 21, 1) << 1) | arm64_insn_bits(insn, 20, 1);
	switch (opcode)
	{
		case 0x1: return u ? OP_NONE : OP_FMLA;
		case 0x5: return u ? OP_NONE : OP_FMLS;
		case 0x9: return u ? OP_FMULX : OP_FMUL;
		default: return OP_NONE;
	}
}

// 01 U 11111 00 L M Rm opcode H 0 Rn Rd: scalar by element
static bool simd_scalar_elem_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;
	unsigned rm, index;
	enum binop op = by_element_op(insn, &rm, &index);
	uint16_t m;

	if (state->fpsimd == NULL || op == OP_NONE)
		return false;
	c = ctx_begin(state);
	m = get_v(state, rm).h[index];
	set_h(state, rd_of(insn), do_binop(&c, op, get_h(state, rn_of(insn)), m, get_h(state, rd_of(insn))));
	return finish(state, &c);
}

// 0 Q U 01111 00 L M Rm opcode H 0 Rn Rd: vector by element
static bool simd_vector_elem_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;
	unsigned rm, index;
	enum binop op = by_element_op(insn, &rm, &index);
	unsigned lanes = arm64_insn_bits(insn, 30, 1) ? 8 : 4;
	union vreg n, d, r;
	uint16_t m;

	if (state->fpsimd == NULL || op == OP_NONE)
		return false;
	c = ctx_begin(state);
	m = get_v(state, rm).h[index];
	n = get_v(state, rn_of(insn));
	d = get_v(state, rd_of(insn));
	r.q = 0;
	for (unsigned i = 0; i < lanes; i++)
		r.h[i] = do_binop(&c, op, n.h[i], m, d.h[i]);
	set_v(state, rd_of(insn), r);
	return finish(state, &c);
}

// shift by immediate with immh 001x (16-bit lanes), fbits 32 - immh:immb: opcode 11100 SCVTF/UCVTF, 11111
// FCVTZS/FCVTZU (U: unsigned)
static uint16_t shift_imm_lane(struct fp16_ctx* c, uint32_t insn, uint16_t value)
{
	unsigned fbits = 32 - arm64_insn_bits(insn, 16, 7);
	bool is_unsigned = arm64_insn_bits(insn, 29, 1);

	if (arm64_insn_bits(insn, 11, 5) == 0x1c)
		return fixed_to_fp(c, value, fbits, is_unsigned, 16);
	return (uint16_t) fp_to_fixed(c, value, fbits, is_unsigned, 16, ROUND_ZERO);
}

// 01 U 111110 immh immb opcode 1 Rn Rd: scalar shift by immediate
static bool simd_scalar_shift_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;
	unsigned opcode = arm64_insn_bits(insn, 11, 5);

	if (state->fpsimd == NULL || (opcode != 0x1c && opcode != 0x1f))
		return false;
	c = ctx_begin(state);
	set_h(state, rd_of(insn), shift_imm_lane(&c, insn, get_h(state, rn_of(insn))));
	return finish(state, &c);
}

// 0 Q U 011110 immh immb opcode 1 Rn Rd: vector shift by immediate
static bool simd_vector_shift_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct fp16_ctx c;
	unsigned opcode = arm64_insn_bits(insn, 11, 5);
	unsigned lanes = arm64_insn_bits(insn, 30, 1) ? 8 : 4;
	union vreg n, r;

	if (state->fpsimd == NULL || (opcode != 0x1c && opcode != 0x1f))
		return false;
	c = ctx_begin(state);
	n = get_v(state, rn_of(insn));
	r.q = 0;
	for (unsigned i = 0; i < lanes; i++)
		r.h[i] = shift_imm_lane(&c, insn, n.h[i]);
	set_v(state, rd_of(insn), r);
	return finish(state, &c);
}

// 0 Q 0 0111100000 abc 1111 1 1 defgh Rd: FMOV (vector, immediate, half)
static uint16_t vector_imm_value(uint32_t insn)
{
	return expand_imm_h((arm64_insn_bits(insn, 16, 3) << 5) | arm64_insn_bits(insn, 5, 5));
}

static bool simd_vector_imm_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	unsigned lanes = arm64_insn_bits(insn, 30, 1) ? 8 : 4;
	uint16_t value = vector_imm_value(insn);
	union vreg r;

	if (state->fpsimd == NULL)
		return false;
	r.q = 0;
	for (unsigned i = 0; i < lanes; i++)
		r.h[i] = value;
	set_v(state, rd_of(insn), r);
	state->regs->pc += 4;
	return true;
}

static bool simd_vector_imm_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	bool q = arm64_insn_bits(insn, 30, 1);
	unsigned rd = rd_of(insn);
	uint16_t value = vector_imm_value(insn);

	// MOVI Vd.<4H|8H>, #high, LSL #8, then ORR Vd.<4H|8H>, #low
	arm64_insn_emit(seq, enc_mod_imm(q, 0, 0xa, value >> 8, rd));
	if (value & 0xff)
		arm64_insn_emit(seq, enc_mod_imm(q, 0, 0x9, value & 0xff, rd));
	return true;
}

// ---- the table -------------------------------------------------------------------------------------------------

#define F "FEAT_FP16"

// scalar floating-point
#define S1(op, name, replace) { 0xfffffc00u, 0x1ee04000u | ((op) << 15), name, F, replace, scalar_1src_emulate }
#define S2(op, name) { 0xffe0fc00u, 0x1ee00800u | ((op) << 12), name, F, NULL, scalar_2src_emulate }
#define S3(o1, o0, name) { 0xffe08000u, 0x1fc00000u | ((o1) << 21) | ((o0) << 15), name, F, NULL, scalar_3src_emulate }
#define SI(sf, rmode, op, name, replace) \
	{ 0xfffffc00u, ((sf) << 31) | 0x1ee00000u | ((rmode) << 19) | ((op) << 16), name, F, replace, scalar_int_emulate }
// sf 0 needs scale >= 32
#define SX(sf, rmode, op, name) \
	{ (sf) ? 0xffff0000u : 0xffff8000u, \
		((sf) << 31) | 0x1ec00000u | ((rmode) << 19) | ((op) << 16) | ((sf) ? 0 : 0x8000u), \
		name, F, NULL, scalar_fixed_emulate }
// AdvSIMD
#define A3S(u, a, op, name) \
	{ 0xffe0fc00u, 0x5e400400u | ((u) << 29) | ((a) << 23) | ((op) << 11), name, F, NULL, simd_scalar_3same_emulate }
#define A3V(u, a, op, name) \
	{ 0xbfe0fc00u, 0x0e400400u | ((u) << 29) | ((a) << 23) | ((op) << 11), name, F, NULL, simd_vector_3same_emulate }
#define A2S(u, a, op, name) \
	{ 0xfffffc00u, 0x5e780800u | ((u) << 29) | ((a) << 23) | ((op) << 12), name, F, NULL, simd_scalar_2misc_emulate }
#define A2V(u, a, op, name, replace) \
	{ 0xbffffc00u, 0x0e780800u | ((u) << 29) | ((a) << 23) | ((op) << 12), name, F, replace, simd_vector_2misc_emulate }
#define APS(size, op, name) \
	{ 0xfffffc00u, 0x5e300800u | ((size) << 22) | ((op) << 12), name, F, NULL, simd_scalar_pairwise_emulate }
#define AAV(a, op, name) { 0xbffffc00u, 0x0e300800u | ((a) << 23) | ((op) << 12), name, F, NULL, simd_across_emulate }
#define AES(u, op, name) \
	{ 0xffc0f400u, 0x5f000000u | ((u) << 29) | ((op) << 12), name, F, NULL, simd_scalar_elem_emulate }
#define AEV(u, op, name) \
	{ 0xbfc0f400u, 0x0f000000u | ((u) << 29) | ((op) << 12), name, F, NULL, simd_vector_elem_emulate }
#define ASS(u, op, name) \
	{ 0xfff0fc00u, 0x5f100400u | ((u) << 29) | ((op) << 11), name, F, NULL, simd_scalar_shift_emulate }
#define ASV(u, op, name) \
	{ 0xbff0fc00u, 0x0f100400u | ((u) << 29) | ((op) << 11), name, F, NULL, simd_vector_shift_emulate }

const struct arm64_insn_entry arm64_insn_table_fp16[] = {
	// floating-point data-processing (1 source)
	S1(0x0, "FMOV (register, half)", scalar_1src_replace),
	S1(0x1, "FABS (scalar, half)", scalar_1src_replace),
	S1(0x2, "FNEG (scalar, half)", scalar_1src_replace),
	S1(0x3, "FSQRT (scalar, half)", NULL),
	S1(0x8, "FRINTN (scalar, half)", NULL),
	S1(0x9, "FRINTP (scalar, half)", NULL),
	S1(0xa, "FRINTM (scalar, half)", NULL),
	S1(0xb, "FRINTZ (scalar, half)", NULL),
	S1(0xc, "FRINTA (scalar, half)", NULL),
	S1(0xe, "FRINTX (scalar, half)", NULL),
	S1(0xf, "FRINTI (scalar, half)", NULL),

	// floating-point data-processing (2 source)
	S2(0x0, "FMUL (scalar, half)"),
	S2(0x1, "FDIV (scalar, half)"),
	S2(0x2, "FADD (scalar, half)"),
	S2(0x3, "FSUB (scalar, half)"),
	S2(0x4, "FMAX (scalar, half)"),
	S2(0x5, "FMIN (scalar, half)"),
	S2(0x6, "FMAXNM (scalar, half)"),
	S2(0x7, "FMINNM (scalar, half)"),
	S2(0x8, "FNMUL (scalar, half)"),

	// floating-point data-processing (3 source)
	S3(0, 0, "FMADD (half)"),
	S3(0, 1, "FMSUB (half)"),
	S3(1, 0, "FNMADD (half)"),
	S3(1, 1, "FNMSUB (half)"),

	// floating-point compare, conditional compare, conditional select, immediate
	{ 0xffe0fc1fu, 0x1ee02000u, "FCMP (half)", F, NULL, scalar_cmp_emulate },
	{ 0xfffffc1fu, 0x1ee02008u, "FCMP (half, zero)", F, NULL, scalar_cmp_emulate },
	{ 0xffe0fc1fu, 0x1ee02010u, "FCMPE (half)", F, NULL, scalar_cmp_emulate },
	{ 0xfffffc1fu, 0x1ee02018u, "FCMPE (half, zero)", F, NULL, scalar_cmp_emulate },
	{ 0xffe00c10u, 0x1ee00400u, "FCCMP (half)", F, NULL, scalar_ccmp_emulate },
	{ 0xffe00c10u, 0x1ee00410u, "FCCMPE (half)", F, NULL, scalar_ccmp_emulate },
	{ 0xffe00c00u, 0x1ee00c00u, "FCSEL (half)", F, scalar_csel_replace, scalar_csel_emulate },
	{ 0xffe01fe0u, 0x1ee01000u, "FMOV (scalar immediate, half)", F, scalar_imm_replace, scalar_imm_emulate },

	// conversion between floating-point and integer
	SI(0, 0, 0, "FCVTNS (half to 32-bit)", NULL),
	SI(0, 0, 1, "FCVTNU (half to 32-bit)", NULL),
	SI(0, 0, 2, "SCVTF (32-bit to half)", NULL),
	SI(0, 0, 3, "UCVTF (32-bit to half)", NULL),
	SI(0, 0, 4, "FCVTAS (half to 32-bit)", NULL),
	SI(0, 0, 5, "FCVTAU (half to 32-bit)", NULL),
	SI(0, 0, 6, "FMOV (half to 32-bit)", scalar_int_replace),
	SI(0, 0, 7, "FMOV (32-bit to half)", scalar_int_replace),
	SI(0, 1, 0, "FCVTPS (half to 32-bit)", NULL),
	SI(0, 1, 1, "FCVTPU (half to 32-bit)", NULL),
	SI(0, 2, 0, "FCVTMS (half to 32-bit)", NULL),
	SI(0, 2, 1, "FCVTMU (half to 32-bit)", NULL),
	SI(0, 3, 0, "FCVTZS (half to 32-bit)", NULL),
	SI(0, 3, 1, "FCVTZU (half to 32-bit)", NULL),
	SI(1, 0, 0, "FCVTNS (half to 64-bit)", NULL),
	SI(1, 0, 1, "FCVTNU (half to 64-bit)", NULL),
	SI(1, 0, 2, "SCVTF (64-bit to half)", NULL),
	SI(1, 0, 3, "UCVTF (64-bit to half)", NULL),
	SI(1, 0, 4, "FCVTAS (half to 64-bit)", NULL),
	SI(1, 0, 5, "FCVTAU (half to 64-bit)", NULL),
	SI(1, 0, 6, "FMOV (half to 64-bit)", scalar_int_replace),
	SI(1, 0, 7, "FMOV (64-bit to half)", scalar_int_replace),
	SI(1, 1, 0, "FCVTPS (half to 64-bit)", NULL),
	SI(1, 1, 1, "FCVTPU (half to 64-bit)", NULL),
	SI(1, 2, 0, "FCVTMS (half to 64-bit)", NULL),
	SI(1, 2, 1, "FCVTMU (half to 64-bit)", NULL),
	SI(1, 3, 0, "FCVTZS (half to 64-bit)", NULL),
	SI(1, 3, 1, "FCVTZU (half to 64-bit)", NULL),

	// conversion between floating-point and fixed-point
	SX(0, 0, 2, "SCVTF (32-bit fixed to half)"),
	SX(0, 0, 3, "UCVTF (32-bit fixed to half)"),
	SX(0, 3, 0, "FCVTZS (half to 32-bit fixed)"),
	SX(0, 3, 1, "FCVTZU (half to 32-bit fixed)"),
	SX(1, 0, 2, "SCVTF (64-bit fixed to half)"),
	SX(1, 0, 3, "UCVTF (64-bit fixed to half)"),
	SX(1, 3, 0, "FCVTZS (half to 64-bit fixed)"),
	SX(1, 3, 1, "FCVTZU (half to 64-bit fixed)"),

	// AdvSIMD scalar three same FP16
	A3S(0, 0, 3, "FMULX (scalar SIMD, half)"),
	A3S(0, 0, 4, "FCMEQ (scalar SIMD, half)"),
	A3S(0, 0, 7, "FRECPS (scalar SIMD, half)"),
	A3S(0, 1, 7, "FRSQRTS (scalar SIMD, half)"),
	A3S(1, 0, 4, "FCMGE (scalar SIMD, half)"),
	A3S(1, 0, 5, "FACGE (scalar SIMD, half)"),
	A3S(1, 1, 2, "FABD (scalar SIMD, half)"),
	A3S(1, 1, 4, "FCMGT (scalar SIMD, half)"),
	A3S(1, 1, 5, "FACGT (scalar SIMD, half)"),

	// AdvSIMD scalar two-register misc FP16
	A2S(0, 0, 0x1a, "FCVTNS (scalar SIMD, half)"),
	A2S(0, 0, 0x1b, "FCVTMS (scalar SIMD, half)"),
	A2S(0, 0, 0x1c, "FCVTAS (scalar SIMD, half)"),
	A2S(0, 0, 0x1d, "SCVTF (scalar SIMD, half)"),
	A2S(0, 1, 0x0c, "FCMGT (scalar SIMD zero, half)"),
	A2S(0, 1, 0x0d, "FCMEQ (scalar SIMD zero, half)"),
	A2S(0, 1, 0x0e, "FCMLT (scalar SIMD zero, half)"),
	A2S(0, 1, 0x1a, "FCVTPS (scalar SIMD, half)"),
	A2S(0, 1, 0x1b, "FCVTZS (scalar SIMD, half)"),
	A2S(0, 1, 0x1d, "FRECPE (scalar SIMD, half)"),
	A2S(0, 1, 0x1f, "FRECPX (scalar SIMD, half)"),
	A2S(1, 0, 0x1a, "FCVTNU (scalar SIMD, half)"),
	A2S(1, 0, 0x1b, "FCVTMU (scalar SIMD, half)"),
	A2S(1, 0, 0x1c, "FCVTAU (scalar SIMD, half)"),
	A2S(1, 0, 0x1d, "UCVTF (scalar SIMD, half)"),
	A2S(1, 1, 0x0c, "FCMGE (scalar SIMD zero, half)"),
	A2S(1, 1, 0x0d, "FCMLE (scalar SIMD zero, half)"),
	A2S(1, 1, 0x1a, "FCVTPU (scalar SIMD, half)"),
	A2S(1, 1, 0x1b, "FCVTZU (scalar SIMD, half)"),
	A2S(1, 1, 0x1d, "FRSQRTE (scalar SIMD, half)"),

	// AdvSIMD scalar pairwise (Vn.2H)
	APS(0, 0x0c, "FMAXNMP (scalar, half)"),
	APS(0, 0x0d, "FADDP (scalar, half)"),
	APS(0, 0x0f, "FMAXP (scalar, half)"),
	APS(2, 0x0c, "FMINNMP (scalar, half)"),
	APS(2, 0x0f, "FMINP (scalar, half)"),

	// AdvSIMD scalar by element
	AES(0, 0x1, "FMLA (scalar by element, half)"),
	AES(0, 0x5, "FMLS (scalar by element, half)"),
	AES(0, 0x9, "FMUL (scalar by element, half)"),
	AES(1, 0x9, "FMULX (scalar by element, half)"),

	// AdvSIMD scalar shift by immediate (fixed-point)
	ASS(0, 0x1c, "SCVTF (scalar SIMD fixed, half)"),
	ASS(0, 0x1f, "FCVTZS (scalar SIMD fixed, half)"),
	ASS(1, 0x1c, "UCVTF (scalar SIMD fixed, half)"),
	ASS(1, 0x1f, "FCVTZU (scalar SIMD fixed, half)"),

	// AdvSIMD three same FP16
	A3V(0, 0, 0, "FMAXNM (vector, half)"),
	A3V(0, 0, 1, "FMLA (vector, half)"),
	A3V(0, 0, 2, "FADD (vector, half)"),
	A3V(0, 0, 3, "FMULX (vector, half)"),
	A3V(0, 0, 4, "FCMEQ (vector, half)"),
	A3V(0, 0, 6, "FMAX (vector, half)"),
	A3V(0, 0, 7, "FRECPS (vector, half)"),
	A3V(0, 1, 0, "FMINNM (vector, half)"),
	A3V(0, 1, 1, "FMLS (vector, half)"),
	A3V(0, 1, 2, "FSUB (vector, half)"),
	A3V(0, 1, 6, "FMIN (vector, half)"),
	A3V(0, 1, 7, "FRSQRTS (vector, half)"),
	A3V(1, 0, 0, "FMAXNMP (vector, half)"),
	A3V(1, 0, 2, "FADDP (vector, half)"),
	A3V(1, 0, 3, "FMUL (vector, half)"),
	A3V(1, 0, 4, "FCMGE (vector, half)"),
	A3V(1, 0, 5, "FACGE (vector, half)"),
	A3V(1, 0, 6, "FMAXP (vector, half)"),
	A3V(1, 0, 7, "FDIV (vector, half)"),
	A3V(1, 1, 0, "FMINNMP (vector, half)"),
	A3V(1, 1, 2, "FABD (vector, half)"),
	A3V(1, 1, 4, "FCMGT (vector, half)"),
	A3V(1, 1, 5, "FACGT (vector, half)"),
	A3V(1, 1, 6, "FMINP (vector, half)"),

	// AdvSIMD two-register misc FP16
	A2V(0, 0, 0x18, "FRINTN (vector, half)", NULL),
	A2V(0, 0, 0x19, "FRINTM (vector, half)", NULL),
	A2V(0, 0, 0x1a, "FCVTNS (vector, half)", NULL),
	A2V(0, 0, 0x1b, "FCVTMS (vector, half)", NULL),
	A2V(0, 0, 0x1c, "FCVTAS (vector, half)", NULL),
	A2V(0, 0, 0x1d, "SCVTF (vector, half)", NULL),
	A2V(0, 1, 0x0c, "FCMGT (vector zero, half)", NULL),
	A2V(0, 1, 0x0d, "FCMEQ (vector zero, half)", NULL),
	A2V(0, 1, 0x0e, "FCMLT (vector zero, half)", NULL),
	A2V(0, 1, 0x0f, "FABS (vector, half)", simd_vector_2misc_replace),
	A2V(0, 1, 0x18, "FRINTP (vector, half)", NULL),
	A2V(0, 1, 0x19, "FRINTZ (vector, half)", NULL),
	A2V(0, 1, 0x1a, "FCVTPS (vector, half)", NULL),
	A2V(0, 1, 0x1b, "FCVTZS (vector, half)", NULL),
	A2V(0, 1, 0x1d, "FRECPE (vector, half)", NULL),
	A2V(1, 0, 0x18, "FRINTA (vector, half)", NULL),
	A2V(1, 0, 0x19, "FRINTX (vector, half)", NULL),
	A2V(1, 0, 0x1a, "FCVTNU (vector, half)", NULL),
	A2V(1, 0, 0x1b, "FCVTMU (vector, half)", NULL),
	A2V(1, 0, 0x1c, "FCVTAU (vector, half)", NULL),
	A2V(1, 0, 0x1d, "UCVTF (vector, half)", NULL),
	A2V(1, 1, 0x0c, "FCMGE (vector zero, half)", NULL),
	A2V(1, 1, 0x0d, "FCMLE (vector zero, half)", NULL),
	A2V(1, 1, 0x0f, "FNEG (vector, half)", simd_vector_2misc_replace),
	A2V(1, 1, 0x19, "FRINTI (vector, half)", NULL),
	A2V(1, 1, 0x1a, "FCVTPU (vector, half)", NULL),
	A2V(1, 1, 0x1b, "FCVTZU (vector, half)", NULL),
	A2V(1, 1, 0x1d, "FRSQRTE (vector, half)", NULL),
	A2V(1, 1, 0x1f, "FSQRT (vector, half)", NULL),

	// AdvSIMD across lanes
	AAV(0, 0x0c, "FMAXNMV (half)"),
	AAV(0, 0x0f, "FMAXV (half)"),
	AAV(1, 0x0c, "FMINNMV (half)"),
	AAV(1, 0x0f, "FMINV (half)"),

	// AdvSIMD vector by element
	AEV(0, 0x1, "FMLA (vector by element, half)"),
	AEV(0, 0x5, "FMLS (vector by element, half)"),
	AEV(0, 0x9, "FMUL (vector by element, half)"),
	AEV(1, 0x9, "FMULX (vector by element, half)"),

	// AdvSIMD modified immediate
	{ 0xbff8fc00u, 0x0f00fc00u, "FMOV (vector immediate, half)", F, simd_vector_imm_replace, simd_vector_imm_emulate },

	// AdvSIMD vector shift by immediate (fixed-point)
	ASV(0, 0x1c, "SCVTF (vector fixed, half)"),
	ASV(0, 0x1f, "FCVTZS (vector fixed, half)"),
	ASV(1, 0x1c, "UCVTF (vector fixed, half)"),
	ASV(1, 0x1f, "FCVTZU (vector fixed, half)"),
};

const unsigned arm64_insn_table_fp16_count = sizeof(arm64_insn_table_fp16) / sizeof(arm64_insn_table_fp16[0]);

#endif // arm64
