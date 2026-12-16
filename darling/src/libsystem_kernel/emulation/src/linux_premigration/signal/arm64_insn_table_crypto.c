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

// FEAT_AES, FEAT_PMULL, FEAT_SHA1, FEAT_SHA256, FEAT_SHA512 and FEAT_SHA3 (see arm64_insn_table.c for how to add an instruction).
//
// None of these read or write FPCR or FPSR. The emulations follow the pseudocode of the Arm ARM (DDI 0487) on
// copies of the source registers, so any of Vd, Vn, Vm and Va may be the same register. Replacements:
//   EOR3, BCAX, RAX1, XAR, SHA1H: short AdvSIMD sequences (EOR, BIC, SHL, SRI, USHR, SLI, FMOV), with a saved
//                                 scratch Q register where Vd is a source the sequence still needs;
//   PMULL, PMULL2 (1Q):           the 64x64 carry-less product from PMULL{,2} .8H byte products (58 instructions);
//   AES*, the other SHA*:         emulated only (an Armv8.0 sequence would be far too long).

#include <darling/emulation/linux_premigration/signal/arm64_insn_emu.h>

#if defined(__aarch64__) || defined(__arm64__)

// ---- helpers for the emulations --------------------------------------------------------------------------------

// A register image: byte i, 32-bit lane i or 64-bit lane i (little-endian, as in the register).
union vec
{
	uint8_t b[16];
	uint32_t s[4];
	uint64_t d[2];
};

static union vec vget(struct arm64_insn_state* state, unsigned n)
{
	union vec v;
	__builtin_memcpy(&v, arm64_insn_vreg(state, n), 16);
	return v;
}

static void vset(struct arm64_insn_state* state, unsigned n, union vec v)
{
	__builtin_memcpy(arm64_insn_vreg(state, n), &v, 16);
}

static inline unsigned rd_of(uint32_t insn) { return insn & 0x1f; }
static inline unsigned rn_of(uint32_t insn) { return (insn >> 5) & 0x1f; }
static inline unsigned rm_of(uint32_t insn) { return (insn >> 16) & 0x1f; }
static inline unsigned ra_of(uint32_t insn) { return (insn >> 10) & 0x1f; }

static inline uint32_t ror32(uint32_t x, unsigned n) { return (x >> n) | (x << ((32 - n) & 31)); }
static inline uint32_t rol32(uint32_t x, unsigned n) { return ror32(x, (32 - n) & 31); }
static inline uint64_t ror64(uint64_t x, unsigned n) { return (x >> n) | (x << ((64 - n) & 63)); }
static inline uint64_t rol64(uint64_t x, unsigned n) { return ror64(x, (64 - n) & 63); }

// ---- encoders for the replacements (AdvSIMD, Armv8.0) ----------------------------------------------------------

// EOR/BIC/AND/ORR Vd.16B, Vn.16B, Vm.16B
static inline uint32_t enc_eor16(unsigned d, unsigned n, unsigned m) { return 0x6e201c00u | (m << 16) | (n << 5) | d; }
static inline uint32_t enc_bic16(unsigned d, unsigned n, unsigned m) { return 0x4e601c00u | (m << 16) | (n << 5) | d; }
static inline uint32_t enc_orr16(unsigned d, unsigned n, unsigned m) { return 0x4ea01c00u | (m << 16) | (n << 5) | d; }

// USHR (shift 1-64), SRI (1-64), SHL (0-63), SLI (0-63) Vd.2D, Vn.2D, #shift
static inline uint32_t enc_ushr2d(unsigned d, unsigned n, unsigned shift)
{
	return 0x6f000400u | ((128 - shift) << 16) | (n << 5) | d;
}

static inline uint32_t enc_sri2d(unsigned d, unsigned n, unsigned shift)
{
	return 0x6f004400u | ((128 - shift) << 16) | (n << 5) | d;
}

static inline uint32_t enc_shl2d(unsigned d, unsigned n, unsigned shift)
{
	return 0x4f005400u | ((64 + shift) << 16) | (n << 5) | d;
}

static inline uint32_t enc_sli2d(unsigned d, unsigned n, unsigned shift)
{
	return 0x6f005400u | ((64 + shift) << 16) | (n << 5) | d;
}

// SHL Vd.2S, Vn.2S, #shift (0-31) and SRI Vd.2S, Vn.2S, #shift (1-32)
static inline uint32_t enc_shl2s(unsigned d, unsigned n, unsigned shift)
{
	return 0x0f005400u | ((32 + shift) << 16) | (n << 5) | d;
}

static inline uint32_t enc_sri2s(unsigned d, unsigned n, unsigned shift)
{
	return 0x2f004400u | ((64 - shift) << 16) | (n << 5) | d;
}

// FMOV Sd, Sn (a bit copy: no exceptions, no flushing; bits 127:32 of Vd become zero)
static inline uint32_t enc_fmov_s(unsigned d, unsigned n) { return 0x1e204000u | (n << 5) | d; }

// EXT Vd.16B, Vn.16B, Vm.16B, #index
static inline uint32_t enc_ext16(unsigned d, unsigned n, unsigned m, unsigned index)
{
	return 0x6e000000u | (m << 16) | (index << 11) | (n << 5) | d;
}

// PMULL Vd.8H, Vn.8B, Vm.8B (upper false) and PMULL2 Vd.8H, Vn.16B, Vm.16B (upper true)
static inline uint32_t enc_pmull8(bool upper, unsigned d, unsigned n, unsigned m)
{
	return 0x0e20e000u | (upper ? 0x40000000u : 0) | (m << 16) | (n << 5) | d;
}

// A scratch Q register outside avoid, saved with arm64_insn_save_v() (one per sequence: picks them all at once).
static unsigned pick_scratch_v(uint32_t* avoid)
{
	unsigned t = arm64_insn_scratch_v(*avoid);
	*avoid |= 1u << t;
	return t;
}

// ---- FEAT_AES: AESE, AESD, AESMC, AESIMC -----------------------------------------------------------------------
// 0100 1110 0010 1000 0100 10 Rn Rd   AESE   Vd.16B, Vn.16B: Vd = ShiftRows(SubBytes(Vd EOR Vn))
// 0100 1110 0010 1000 0101 10 Rn Rd   AESD   Vd.16B, Vn.16B: Vd = InvShiftRows(InvSubBytes(Vd EOR Vn))
// 0100 1110 0010 1000 0110 10 Rn Rd   AESMC  Vd.16B, Vn.16B: Vd = MixColumns(Vn)
// 0100 1110 0010 1000 0111 10 Rn Rd   AESIMC Vd.16B, Vn.16B: Vd = InvMixColumns(Vn)
// Byte i of the register is byte i of the AES state (column i / 4, row i % 4).

static const uint8_t aes_sbox[256] = {
	0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
	0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
	0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
	0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
	0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
	0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
	0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
	0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
	0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
	0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
	0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
	0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
	0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
	0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
	0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
	0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

static const uint8_t aes_inv_sbox[256] = {
	0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38, 0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb,
	0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87, 0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb,
	0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2, 0x23, 0x3d, 0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
	0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2, 0x76, 0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25,
	0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16, 0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92,
	0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda, 0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
	0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a, 0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06,
	0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02, 0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b,
	0x3a, 0x91, 0x11, 0x41, 0x4f, 0x67, 0xdc, 0xea, 0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
	0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85, 0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e,
	0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89, 0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b,
	0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20, 0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
	0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31, 0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f,
	0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d, 0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef,
	0xa0, 0xe0, 0x3b, 0x4d, 0xae, 0x2a, 0xf5, 0xb0, 0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
	0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26, 0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d,
};

// ShiftRows: byte i of the result is byte aes_shift[i] of the operand (row r moves r columns left); InvShiftRows
// takes byte aes_inv_shift[i].
static const uint8_t aes_shift[16] = { 0, 5, 10, 15, 4, 9, 14, 3, 8, 13, 2, 7, 12, 1, 6, 11 };
static const uint8_t aes_inv_shift[16] = { 0, 13, 10, 7, 4, 1, 14, 11, 8, 5, 2, 15, 12, 9, 6, 3 };

// Multiplication in GF(2^8) modulo x^8 + x^4 + x^3 + x + 1.
static uint8_t gf_mul(uint8_t a, uint8_t b)
{
	uint8_t product = 0;
	for (unsigned i = 0; i < 8; i++)
	{
		if (b & 1)
			product ^= a;
		a = (uint8_t) ((a << 1) ^ ((a & 0x80) ? 0x1b : 0));
		b >>= 1;
	}
	return product;
}

// The MixColumns (2 3 1 1) and InvMixColumns (14 11 13 9) circulant matrices, applied to each column.
static union vec aes_mix(union vec in, const uint8_t coef[4])
{
	union vec out;
	for (unsigned c = 0; c < 4; c++)
	{
		for (unsigned r = 0; r < 4; r++)
		{
			uint8_t sum = 0;
			for (unsigned k = 0; k < 4; k++)
				sum ^= gf_mul(coef[k], in.b[4 * c + ((r + k) & 3)]);
			out.b[4 * c + r] = sum;
		}
	}
	return out;
}

static bool aes_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	static const uint8_t mix[4] = { 2, 3, 1, 1 };
	static const uint8_t inv_mix[4] = { 14, 11, 13, 9 };

	if (state->fpsimd == NULL)
		return false;

	union vec d = vget(state, rd_of(insn));
	union vec n = vget(state, rn_of(insn));
	union vec result;

	switch (arm64_insn_bits(insn, 12, 2))
	{
		case 0: // AESE
			for (unsigned i = 0; i < 16; i++)
				result.b[i] = aes_sbox[d.b[aes_shift[i]] ^ n.b[aes_shift[i]]];
			break;
		case 1: // AESD
			for (unsigned i = 0; i < 16; i++)
				result.b[i] = aes_inv_sbox[d.b[aes_inv_shift[i]] ^ n.b[aes_inv_shift[i]]];
			break;
		case 2: // AESMC
			result = aes_mix(n, mix);
			break;
		default: // AESIMC
			result = aes_mix(n, inv_mix);
			break;
	}

	vset(state, rd_of(insn), result);
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_PMULL: PMULL, PMULL2 (1Q) ----------------------------------------------------------------------------
// 0 Q 0 01110 11 1 Rm 1110 00 Rn Rd   PMULL{2} Vd.1Q, Vn.1D|2D, Vm.1D|2D
// Vd = the 128-bit carry-less (polynomial over GF(2)) product of doubleword Q of Vn and of Vm.
//
// The replacement builds it from PMULL{2} .8H (Armv8.0), which multiplies eight byte pairs a[k] * b[k] into
// 16-bit lanes, at bit 16k. The full product is the sum of a[i] * b[j] at bit 8(i + j). For r = 1-7,
// A >> 8r (USHR .2D, so the upper doubleword of each operand shifts too, for PMULL2) puts a[k + r] in byte k, and
// PMULL with B gives a[k + r] * b[k] in lane k: at bit 16k, where it belongs at 16k + 8r. The same holds for
// a[k] * b[k + r] with B >> 8r. So the product is P0 + sum over r of P_r << 8r, P_r being those two PMULLs
// added; Horner's rule does the shifts: acc = P7; acc = (acc << 8) + P_r for r = 6 to 1; result = (acc << 8) + P0.
// acc has its top byte clear before every shift, so the shift is EXT #15 of acc with itself (a byte rotation).

static void clmul64(uint64_t a, uint64_t b, union vec* out)
{
	uint64_t lo = 0, hi = 0;
	for (unsigned i = 0; i < 64; i++)
	{
		if ((b >> i) & 1)
		{
			lo ^= a << i;
			if (i != 0)
				hi ^= a >> (64 - i);
		}
	}
	out->d[0] = lo;
	out->d[1] = hi;
}

static bool pmull_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	bool upper = arm64_insn_bits(insn, 30, 1);
	unsigned d = rd_of(insn), n = rn_of(insn), m = rm_of(insn);
	uint32_t avoid = (1u << d) | (1u << n) | (1u << m);
	unsigned acc = pick_scratch_v(&avoid);
	unsigned ta = pick_scratch_v(&avoid);
	unsigned tb = pick_scratch_v(&avoid);

	arm64_insn_save_v(seq, 0, (1u << acc) | (1u << ta) | (1u << tb), false);
	for (unsigned r = 7; r >= 1; r--)
	{
		unsigned pa = r == 7 ? acc : ta;
		arm64_insn_emit(seq, enc_ushr2d(ta, n, 8 * r));
		arm64_insn_emit(seq, enc_ushr2d(tb, m, 8 * r));
		arm64_insn_emit(seq, enc_pmull8(upper, pa, ta, m));
		arm64_insn_emit(seq, enc_pmull8(upper, tb, n, tb));
		if (r != 7)
		{
			arm64_insn_emit(seq, enc_ext16(acc, acc, acc, 15));
			arm64_insn_emit(seq, enc_eor16(acc, acc, ta));
		}
		arm64_insn_emit(seq, enc_eor16(acc, acc, tb));
	}
	arm64_insn_emit(seq, enc_ext16(acc, acc, acc, 15));
	arm64_insn_emit(seq, enc_pmull8(upper, ta, n, m));
	arm64_insn_emit(seq, enc_eor16(d, acc, ta));
	arm64_insn_restore(seq);
	return true;
}

static bool pmull_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;

	unsigned part = arm64_insn_bits(insn, 30, 1);
	union vec n = vget(state, rn_of(insn));
	union vec m = vget(state, rm_of(insn));
	union vec result;

	clmul64(n.d[part], m.d[part], &result);
	vset(state, rd_of(insn), result);
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_SHA1: SHA1C, SHA1P, SHA1M, SHA1SU0, SHA1H, SHA1SU1 ---------------------------------------------------
// 0101 1110 000 Rm 0 opc 00 Rn Rd   opc 000 SHA1C Qd, Sn, Vm.4S; 001 SHA1P; 010 SHA1M; 011 SHA1SU0 Vd.4S, Vn.4S, Vm.4S
// 0101 1110 0010 1000 0 opc 10 Rn Rd   opc 000 SHA1H Sd, Sn; 001 SHA1SU1 Vd.4S, Vn.4S

static inline uint32_t sha_choose(uint32_t x, uint32_t y, uint32_t z) { return ((y ^ z) & x) ^ z; }
static inline uint32_t sha_parity(uint32_t x, uint32_t y, uint32_t z) { return x ^ y ^ z; }
static inline uint32_t sha_majority(uint32_t x, uint32_t y, uint32_t z) { return (x & y) | ((x | y) & z); }

static bool sha1_hash_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;

	unsigned opc = arm64_insn_bits(insn, 12, 3);
	union vec x = vget(state, rd_of(insn));
	uint32_t y = vget(state, rn_of(insn)).s[0];
	union vec w = vget(state, rm_of(insn));

	for (unsigned e = 0; e < 4; e++)
	{
		uint32_t t;
		if (opc == 0)
			t = sha_choose(x.s[1], x.s[2], x.s[3]);
		else if (opc == 1)
			t = sha_parity(x.s[1], x.s[2], x.s[3]);
		else
			t = sha_majority(x.s[1], x.s[2], x.s[3]);
		y = y + rol32(x.s[0], 5) + t + w.s[e];
		x.s[1] = rol32(x.s[1], 30);
		// <Y, X> = ROL(Y : X, 32)
		uint32_t top = x.s[3];
		x.s[3] = x.s[2];
		x.s[2] = x.s[1];
		x.s[1] = x.s[0];
		x.s[0] = y;
		y = top;
	}

	vset(state, rd_of(insn), x);
	state->regs->pc += 4;
	return true;
}

static bool sha1su0_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;

	union vec op1 = vget(state, rd_of(insn));
	union vec op2 = vget(state, rn_of(insn));
	union vec op3 = vget(state, rm_of(insn));
	union vec result;

	// result = op2<63:0> : op1<127:64>, EOR op1 EOR op3
	result.d[0] = op1.d[1] ^ op1.d[0] ^ op3.d[0];
	result.d[1] = op2.d[0] ^ op1.d[1] ^ op3.d[1];

	vset(state, rd_of(insn), result);
	state->regs->pc += 4;
	return true;
}

// SHA1H Sd, Sn: Sd = ROL(Sn, 30), bits 127:32 of Vd zero. Replacement: the rotation in T.2S (SHL #30, SRI #2), then
// FMOV Sd, Ts; T is Vd unless Vd is Vn.
static bool sha1h_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned d = rd_of(insn), n = rn_of(insn);
	unsigned t = d;

	if (d == n)
	{
		uint32_t avoid = 1u << n;
		t = pick_scratch_v(&avoid);
		arm64_insn_save_v(seq, 0, 1u << t, false);
	}
	arm64_insn_emit(seq, enc_shl2s(t, n, 30));
	arm64_insn_emit(seq, enc_sri2s(t, n, 2));
	arm64_insn_emit(seq, enc_fmov_s(d, t));
	arm64_insn_restore(seq);
	return true;
}

static bool sha1h_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;

	union vec result = { .d = { 0, 0 } };
	result.s[0] = rol32(vget(state, rn_of(insn)).s[0], 30);

	vset(state, rd_of(insn), result);
	state->regs->pc += 4;
	return true;
}

static bool sha1su1_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;

	union vec x = vget(state, rd_of(insn));
	union vec y = vget(state, rn_of(insn));
	union vec t, result;

	// T = X EOR LSR(Y, 32)
	t.s[0] = x.s[0] ^ y.s[1];
	t.s[1] = x.s[1] ^ y.s[2];
	t.s[2] = x.s[2] ^ y.s[3];
	t.s[3] = x.s[3];
	result.s[0] = rol32(t.s[0], 1);
	result.s[1] = rol32(t.s[1], 1);
	result.s[2] = rol32(t.s[2], 1);
	result.s[3] = rol32(t.s[3], 1) ^ rol32(t.s[0], 2);

	vset(state, rd_of(insn), result);
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_SHA256: SHA256H, SHA256H2, SHA256SU0, SHA256SU1 ------------------------------------------------------
// 0101 1110 000 Rm 0 opc 00 Rn Rd   opc 100 SHA256H Qd, Qn, Vm.4S; 101 SHA256H2 Qd, Qn, Vm.4S;
//                                   110 SHA256SU1 Vd.4S, Vn.4S, Vm.4S
// 0101 1110 0010 1000 0 010 10 Rn Rd   SHA256SU0 Vd.4S, Vn.4S

static inline uint32_t sha256_sigma0(uint32_t x) { return ror32(x, 2) ^ ror32(x, 13) ^ ror32(x, 22); }
static inline uint32_t sha256_sigma1(uint32_t x) { return ror32(x, 6) ^ ror32(x, 11) ^ ror32(x, 25); }

// SHA256hash(X, Y, W, part1)
static union vec sha256_hash(union vec x, union vec y, union vec w, bool part1)
{
	for (unsigned e = 0; e < 4; e++)
	{
		uint32_t chs = sha_choose(y.s[0], y.s[1], y.s[2]);
		uint32_t maj = sha_majority(x.s[0], x.s[1], x.s[2]);
		uint32_t t = y.s[3] + sha256_sigma1(y.s[0]) + chs + w.s[e];
		x.s[3] = t + x.s[3];
		y.s[3] = t + sha256_sigma0(x.s[0]) + maj;
		// <Y, X> = ROL(Y : X, 32)
		uint32_t y_top = y.s[3], x_top = x.s[3];
		y.s[3] = y.s[2];
		y.s[2] = y.s[1];
		y.s[1] = y.s[0];
		y.s[0] = x_top;
		x.s[3] = x.s[2];
		x.s[2] = x.s[1];
		x.s[1] = x.s[0];
		x.s[0] = y_top;
	}
	return part1 ? x : y;
}

static bool sha256h_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;

	union vec d = vget(state, rd_of(insn));
	union vec n = vget(state, rn_of(insn));
	union vec m = vget(state, rm_of(insn));
	bool part1 = arm64_insn_bits(insn, 12, 3) == 4;

	vset(state, rd_of(insn), part1 ? sha256_hash(d, n, m, true) : sha256_hash(n, d, m, false));
	state->regs->pc += 4;
	return true;
}

static bool sha256su0_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;

	union vec op1 = vget(state, rd_of(insn));
	union vec op2 = vget(state, rn_of(insn));
	union vec result;
	// T = operand2<31:0> : operand1<127:32>
	uint32_t t[4] = { op1.s[1], op1.s[2], op1.s[3], op2.s[0] };

	for (unsigned e = 0; e < 4; e++)
		result.s[e] = (ror32(t[e], 7) ^ ror32(t[e], 18) ^ (t[e] >> 3)) + op1.s[e];

	vset(state, rd_of(insn), result);
	state->regs->pc += 4;
	return true;
}

static bool sha256su1_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;

	union vec op1 = vget(state, rd_of(insn));
	union vec op2 = vget(state, rn_of(insn));
	union vec op3 = vget(state, rm_of(insn));
	union vec result;
	// T0 = operand3<31:0> : operand2<127:32>; T1 = operand3<127:64>
	uint32_t t0[4] = { op2.s[1], op2.s[2], op2.s[3], op3.s[0] };
	uint32_t t1[2] = { op3.s[2], op3.s[3] };

	for (unsigned e = 0; e < 4; e++)
	{
		// elements 2 and 3 take T1 = result<63:0>
		uint32_t elt = e < 2 ? t1[e] : result.s[e - 2];
		elt = ror32(elt, 17) ^ ror32(elt, 19) ^ (elt >> 10);
		result.s[e] = elt + op1.s[e] + t0[e];
	}

	vset(state, rd_of(insn), result);
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_SHA512: SHA512H, SHA512H2, SHA512SU0, SHA512SU1 ------------------------------------------------------
// 1100 1110 011 Rm 1 0 00 opc Rn Rd   opc 00 SHA512H Qd, Qn, Vm.2D; 01 SHA512H2 Qd, Qn, Vm.2D;
//                                     10 SHA512SU1 Vd.2D, Vn.2D, Vm.2D (11 is RAX1, FEAT_SHA3)
// 1100 1110 1100 0000 1000 00 Rn Rd   SHA512SU0 Vd.2D, Vn.2D

static bool sha512_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;

	union vec w = vget(state, rd_of(insn));
	union vec x = vget(state, rn_of(insn));
	union vec y = vget(state, rm_of(insn));
	union vec result;

	switch (arm64_insn_bits(insn, 10, 2))
	{
		case 0: // SHA512H: X = Vn, Y = Vm, W = Vd
		{
			uint64_t sigma1 = ror64(y.d[1], 14) ^ ror64(y.d[1], 18) ^ ror64(y.d[1], 41);
			uint64_t hi = (y.d[1] & x.d[0]) ^ (~y.d[1] & x.d[1]);
			hi = hi + sigma1 + w.d[1];
			uint64_t tmp = hi + y.d[0];
			sigma1 = ror64(tmp, 14) ^ ror64(tmp, 18) ^ ror64(tmp, 41);
			uint64_t lo = (tmp & y.d[1]) ^ (~tmp & x.d[0]);
			lo = lo + sigma1 + w.d[0];
			result.d[0] = lo;
			result.d[1] = hi;
			break;
		}
		case 1: // SHA512H2: X = Vn, Y = Vm, W = Vd
		{
			uint64_t sigma0 = ror64(y.d[0], 28) ^ ror64(y.d[0], 34) ^ ror64(y.d[0], 39);
			uint64_t hi = (x.d[0] & y.d[1]) ^ (x.d[0] & y.d[0]) ^ (y.d[1] & y.d[0]);
			hi = hi + sigma0 + w.d[1];
			sigma0 = ror64(hi, 28) ^ ror64(hi, 34) ^ ror64(hi, 39);
			uint64_t lo = (hi & y.d[0]) ^ (hi & y.d[1]) ^ (y.d[1] & y.d[0]);
			lo = lo + sigma0 + w.d[0];
			result.d[0] = lo;
			result.d[1] = hi;
			break;
		}
		default: // SHA512SU1: W = Vn, X = Vm, Y = Vd (here: x = Vn, y = Vm, w = Vd)
		{
			for (unsigned e = 0; e < 2; e++)
			{
				uint64_t sigma1 = ror64(x.d[e], 19) ^ ror64(x.d[e], 61) ^ (x.d[e] >> 6);
				result.d[e] = w.d[e] + sigma1 + y.d[e];
			}
			break;
		}
	}

	vset(state, rd_of(insn), result);
	state->regs->pc += 4;
	return true;
}

static bool sha512su0_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;

	union vec w = vget(state, rn_of(insn));
	union vec x = vget(state, rd_of(insn));
	union vec result;

	result.d[0] = x.d[0] + (ror64(x.d[1], 1) ^ ror64(x.d[1], 8) ^ (x.d[1] >> 7));
	result.d[1] = x.d[1] + (ror64(w.d[0], 1) ^ ror64(w.d[0], 8) ^ (w.d[0] >> 7));

	vset(state, rd_of(insn), result);
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_SHA3: EOR3, BCAX, RAX1, XAR --------------------------------------------------------------------------
// 1100 1110 000 Rm 0 Ra Rn Rd   EOR3 Vd.16B, Vn.16B, Vm.16B, Va.16B: Vd = Vn EOR Vm EOR Va
// 1100 1110 001 Rm 0 Ra Rn Rd   BCAX Vd.16B, Vn.16B, Vm.16B, Va.16B: Vd = Vn EOR (Vm AND NOT Va)
// 1100 1110 011 Rm 1000 11 Rn Rd   RAX1 Vd.2D, Vn.2D, Vm.2D: Vd = Vn EOR ROL(Vm, 1), per doubleword
// 1100 1110 100 Rm imm6 Rn Rd   XAR Vd.2D, Vn.2D, Vm.2D, #imm6: Vd = ROR(Vn EOR Vm, imm6), per doubleword
// The replacements build intermediate values in T and write Vd last; T is Vd where Vd is no source still needed,
// otherwise a saved scratch register.

// EOR3 never needs one: the last EOR takes a source that is not Vd, the first one the other two.
static bool eor3_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned d = rd_of(insn), n = rn_of(insn), m = rm_of(insn), a = ra_of(insn);

	if (n != d)
	{
		arm64_insn_emit(seq, enc_eor16(d, m, a));
		arm64_insn_emit(seq, enc_eor16(d, d, n));
	}
	else if (m != d)
	{
		arm64_insn_emit(seq, enc_eor16(d, n, a));
		arm64_insn_emit(seq, enc_eor16(d, d, m));
	}
	else if (a != d)
	{
		arm64_insn_emit(seq, enc_eor16(d, n, m));
		arm64_insn_emit(seq, enc_eor16(d, d, a));
	}
	else
	{
		// Vd EOR Vd EOR Vd is Vd: a MOV to itself
		arm64_insn_emit(seq, enc_orr16(d, d, d));
	}
	return true;
}

// BCAX: BIC T, Vm, Va; EOR Vd, Vn, T
static bool bcax_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned d = rd_of(insn), n = rn_of(insn), m = rm_of(insn), a = ra_of(insn);
	unsigned t = d;

	if (d == n)
	{
		uint32_t avoid = (1u << n) | (1u << m) | (1u << a);
		t = pick_scratch_v(&avoid);
		arm64_insn_save_v(seq, 0, 1u << t, false);
	}
	arm64_insn_emit(seq, enc_bic16(t, m, a));
	arm64_insn_emit(seq, enc_eor16(d, n, t));
	arm64_insn_restore(seq);
	return true;
}

static bool eor3_bcax_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;

	union vec n = vget(state, rn_of(insn));
	union vec m = vget(state, rm_of(insn));
	union vec a = vget(state, ra_of(insn));
	union vec result;
	bool bcax = arm64_insn_bits(insn, 21, 1);

	for (unsigned i = 0; i < 2; i++)
		result.d[i] = bcax ? n.d[i] ^ (m.d[i] & ~a.d[i]) : n.d[i] ^ m.d[i] ^ a.d[i];

	vset(state, rd_of(insn), result);
	state->regs->pc += 4;
	return true;
}

// RAX1: SHL T, Vm, #1; SRI T, Vm, #63; EOR Vd, Vn, T
static bool rax1_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned d = rd_of(insn), n = rn_of(insn), m = rm_of(insn);
	unsigned t = d;

	if (d == n || d == m)
	{
		uint32_t avoid = (1u << n) | (1u << m);
		t = pick_scratch_v(&avoid);
		arm64_insn_save_v(seq, 0, 1u << t, false);
	}
	arm64_insn_emit(seq, enc_shl2d(t, m, 1));
	arm64_insn_emit(seq, enc_sri2d(t, m, 63));
	arm64_insn_emit(seq, enc_eor16(d, n, t));
	arm64_insn_restore(seq);
	return true;
}

static bool rax1_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;

	union vec n = vget(state, rn_of(insn));
	union vec m = vget(state, rm_of(insn));
	union vec result;

	for (unsigned i = 0; i < 2; i++)
		result.d[i] = n.d[i] ^ rol64(m.d[i], 1);

	vset(state, rd_of(insn), result);
	state->regs->pc += 4;
	return true;
}

// XAR #0: EOR Vd, Vn, Vm in place. Otherwise EOR T, Vn, Vm; USHR Vd, T, #imm6; SLI Vd, T, #(64 - imm6), with T
// always a scratch register (USHR writes Vd while SLI still needs T).
static bool xar_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned d = rd_of(insn), n = rn_of(insn), m = rm_of(insn);
	unsigned imm = arm64_insn_bits(insn, 10, 6);

	if (imm == 0)
	{
		arm64_insn_emit(seq, enc_eor16(d, n, m));
		return true;
	}

	uint32_t avoid = (1u << d) | (1u << n) | (1u << m);
	unsigned t = pick_scratch_v(&avoid);
	arm64_insn_save_v(seq, 0, 1u << t, false);
	arm64_insn_emit(seq, enc_eor16(t, n, m));
	arm64_insn_emit(seq, enc_ushr2d(d, t, imm));
	arm64_insn_emit(seq, enc_sli2d(d, t, 64 - imm));
	arm64_insn_restore(seq);
	return true;
}

static bool xar_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	if (state->fpsimd == NULL)
		return false;

	union vec n = vget(state, rn_of(insn));
	union vec m = vget(state, rm_of(insn));
	unsigned imm = arm64_insn_bits(insn, 10, 6);
	union vec result;

	for (unsigned i = 0; i < 2; i++)
		result.d[i] = ror64(n.d[i] ^ m.d[i], imm);

	vset(state, rd_of(insn), result);
	state->regs->pc += 4;
	return true;
}

// ---- the table -------------------------------------------------------------------------------------------------

#define TWO_REG_MASK 0xfffffc00u   // only Rn and Rd variable
#define THREE_REG_MASK 0xffe0fc00u // Rm, Rn and Rd variable
#define FOUR_REG_MASK 0xffe08000u  // Rm, Ra, Rn and Rd variable
#define XAR_MASK 0xffe00000u       // Rm, imm6, Rn and Rd variable

const struct arm64_insn_entry arm64_insn_table_crypto[] = {
	{ TWO_REG_MASK, 0x4e284800u, "AESE", "FEAT_AES", NULL, aes_emulate },
	{ TWO_REG_MASK, 0x4e285800u, "AESD", "FEAT_AES", NULL, aes_emulate },
	{ TWO_REG_MASK, 0x4e286800u, "AESMC", "FEAT_AES", NULL, aes_emulate },
	{ TWO_REG_MASK, 0x4e287800u, "AESIMC", "FEAT_AES", NULL, aes_emulate },

	{ THREE_REG_MASK, 0x0ee0e000u, "PMULL (1Q)", "FEAT_PMULL", pmull_replace, pmull_emulate },
	{ THREE_REG_MASK, 0x4ee0e000u, "PMULL2 (1Q)", "FEAT_PMULL", pmull_replace, pmull_emulate },

	{ THREE_REG_MASK, 0x5e000000u, "SHA1C", "FEAT_SHA1", NULL, sha1_hash_emulate },
	{ THREE_REG_MASK, 0x5e001000u, "SHA1P", "FEAT_SHA1", NULL, sha1_hash_emulate },
	{ THREE_REG_MASK, 0x5e002000u, "SHA1M", "FEAT_SHA1", NULL, sha1_hash_emulate },
	{ THREE_REG_MASK, 0x5e003000u, "SHA1SU0", "FEAT_SHA1", NULL, sha1su0_emulate },
	{ TWO_REG_MASK, 0x5e280800u, "SHA1H", "FEAT_SHA1", sha1h_replace, sha1h_emulate },
	{ TWO_REG_MASK, 0x5e281800u, "SHA1SU1", "FEAT_SHA1", NULL, sha1su1_emulate },

	{ THREE_REG_MASK, 0x5e004000u, "SHA256H", "FEAT_SHA256", NULL, sha256h_emulate },
	{ THREE_REG_MASK, 0x5e005000u, "SHA256H2", "FEAT_SHA256", NULL, sha256h_emulate },
	{ TWO_REG_MASK, 0x5e282800u, "SHA256SU0", "FEAT_SHA256", NULL, sha256su0_emulate },
	{ THREE_REG_MASK, 0x5e006000u, "SHA256SU1", "FEAT_SHA256", NULL, sha256su1_emulate },

	{ THREE_REG_MASK, 0xce608000u, "SHA512H", "FEAT_SHA512", NULL, sha512_emulate },
	{ THREE_REG_MASK, 0xce608400u, "SHA512H2", "FEAT_SHA512", NULL, sha512_emulate },
	{ TWO_REG_MASK, 0xcec08000u, "SHA512SU0", "FEAT_SHA512", NULL, sha512su0_emulate },
	{ THREE_REG_MASK, 0xce608800u, "SHA512SU1", "FEAT_SHA512", NULL, sha512_emulate },

	{ FOUR_REG_MASK, 0xce000000u, "EOR3", "FEAT_SHA3", eor3_replace, eor3_bcax_emulate },
	{ FOUR_REG_MASK, 0xce200000u, "BCAX", "FEAT_SHA3", bcax_replace, eor3_bcax_emulate },
	{ THREE_REG_MASK, 0xce608c00u, "RAX1", "FEAT_SHA3", rax1_replace, rax1_emulate },
	{ XAR_MASK, 0xce800000u, "XAR", "FEAT_SHA3", xar_replace, xar_emulate },
};

const unsigned arm64_insn_table_crypto_count = sizeof(arm64_insn_table_crypto) / sizeof(arm64_insn_table_crypto[0]);

#endif // arm64
