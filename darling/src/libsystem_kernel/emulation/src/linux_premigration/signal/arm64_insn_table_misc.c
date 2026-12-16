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

// FEAT_FlagM, FEAT_FlagM2, FEAT_SB, FEAT_DIT, FEAT_DPB, FEAT_DPB2, FEAT_ECV, FEAT_WFxT, FEAT_LOR, FEAT_XS and
// FEAT_PAuth (see
// arm64_insn_table.c for how to add an instruction).
//
// Where the host's behaviour differs from Apple silicon's on purpose:
//
// - FEAT_DIT: the host has no data-independent timing control. MSR DIT does nothing and MRS DIT reads 0 (what DIT
//   reads as on a CPU that has it but where it was never set). The Armv8.0 data-processing instructions the
//   host does have are not made constant-time by this.
// - FEAT_PAuth: the hint-space forms (PACIASP, AUTIBSP, PACIA1716, XPACLRI, ...) are NOPs on Armv8.0, so on the
//   host nothing is ever signed. The forms outside the hint space follow the same rule, as if the keys were
//   disabled: PAC*, AUT* and XPAC* leave the register unchanged; the branches and loads use the register as it
//   is; PACGA (whose result no pointer carries) always gives 0, so that two computations of a signature agree.
// - FEAT_ECV: CNTVCTSS_EL0 and CNTPCTSS_EL0 read CNTVCT_EL0 after an ISB (which makes it self-synchronized). The
//   physical counter is read as the virtual one, as sigexc.c does when a CNTPCT_EL0 read traps.
// - FEAT_DPB, FEAT_DPB2: DC CVAP and DC CVADP clean to the point of coherency (DC CVAC), the strongest clean the
//   host has; a host without FEAT_DPB has no architected point of persistence to reach. Linux does the same when
//   the CPU has no DCPOP.
// - FEAT_WFxT: WFET and WFIT do not wait (a wait may always end early).
// - FEAT_SB: SB is DSB SY followed by ISB, which also keeps later instructions from running speculatively.
// - FEAT_LOR: the host has no LORegions; LDLAR*/STLLR* are LDAR*/STLR*, whose ordering is stronger.
// - FEAT_XS: DSB <option>nXS is DSB <option>, which also waits for the accesses nXS would not wait for.

#include <darling/emulation/linux_premigration/signal/arm64_insn_emu.h>

#if defined(__aarch64__) || defined(__arm64__)

// ---- encoders (Armv8.0) ----------------------------------------------------------------------------------------

#define ENC_NOP 0xd503201fu
#define ENC_DSB_SY 0xd5033f9fu
#define ENC_ISB 0xd5033fdfu

// UBFM Wd, Wn, #immr, #imms and BFM Wd, Wn, #immr, #imms (32-bit)
static uint32_t enc_ubfm_w(unsigned rd, unsigned rn, unsigned immr, unsigned imms)
{
	return 0x53000000u | (immr << 16) | (imms << 10) | (rn << 5) | rd;
}

static uint32_t enc_bfm_w(unsigned rd, unsigned rn, unsigned immr, unsigned imms)
{
	return 0x33000000u | (immr << 16) | (imms << 10) | (rn << 5) | rd;
}

// LSL/LSR Wd, Wn, #shift (0 < shift < 32), UBFX Wd, Wn, #lsb, #width
static uint32_t enc_lsl_w(unsigned rd, unsigned rn, unsigned shift)
{
	return enc_ubfm_w(rd, rn, (32 - shift) & 31, 31 - shift);
}

static uint32_t enc_lsr_w(unsigned rd, unsigned rn, unsigned shift) { return enc_ubfm_w(rd, rn, shift, 31); }

static uint32_t enc_ubfx_w(unsigned rd, unsigned rn, unsigned lsb, unsigned width)
{
	return enc_ubfm_w(rd, rn, lsb, lsb + width - 1);
}

// BFI Wd, Wn, #lsb, #width: Wd<lsb+width-1:lsb> = Wn<width-1:0>
static uint32_t enc_bfi_w(unsigned rd, unsigned rn, unsigned lsb, unsigned width)
{
	return enc_bfm_w(rd, rn, (32 - lsb) & 31, width - 1);
}

// EXTR Xd, Xn, Xm, #lsb (ROR Xd, Xn, #lsb when Xm is Xn)
static uint32_t enc_extr_x(unsigned rd, unsigned rn, unsigned rm, unsigned lsb)
{
	return 0x93c00000u | (rm << 16) | (lsb << 10) | (rn << 5) | rd;
}

// ADDS Wd, Wn, Wm
static uint32_t enc_adds_w(unsigned rd, unsigned rn, unsigned rm)
{
	return 0x2b000000u | (rm << 16) | (rn << 5) | rd;
}

// EOR Wd, Wn, #(1 << 29)
static uint32_t enc_eor_w_bit29(unsigned rd, unsigned rn)
{
	return 0x52000000u | (3u << 16) | (rn << 5) | rd;
}

// MOVZ Wd, #imm16, LSL #(16 * hw), MOVK Wd, #imm16, LSL #(16 * hw), MOVZ Xd, #0
static uint32_t enc_movz_w(unsigned rd, uint32_t imm16, unsigned hw)
{
	return 0x52800000u | (hw << 21) | (imm16 << 5) | rd;
}

static uint32_t enc_movk_w(unsigned rd, uint32_t imm16, unsigned hw)
{
	return 0x72800000u | (hw << 21) | (imm16 << 5) | rd;
}

static uint32_t enc_movz_x0(unsigned rd) { return 0xd2800000u | rd; }

// LSRV Wd, Wn, Wm
static uint32_t enc_lsrv_w(unsigned rd, unsigned rn, unsigned rm)
{
	return 0x1ac02400u | (rm << 16) | (rn << 5) | rd;
}

// BR Xn, BLR Xn, RET (X30)
static uint32_t enc_br(unsigned rn) { return 0xd61f0000u | (rn << 5); }
static uint32_t enc_blr(unsigned rn) { return 0xd63f0000u | (rn << 5); }
#define ENC_RET 0xd65f03c0u

// LDUR Xt, [Xn|SP, #simm9], LDR Xt, [Xn|SP, #simm9]! (pre-index)
static uint32_t enc_ldur_x(unsigned rt, unsigned rn, int32_t offset)
{
	return 0xf8400000u | (((uint32_t) offset & 0x1ff) << 12) | (rn << 5) | rt;
}

static uint32_t enc_ldr_x_pre(unsigned rt, unsigned rn, int32_t offset)
{
	return 0xf8400c00u | (((uint32_t) offset & 0x1ff) << 12) | (rn << 5) | rt;
}

// DC CVAC, Xt and MRS Xt, CNTVCT_EL0
static uint32_t enc_dc_cvac(unsigned rt) { return 0xd50b7a20u | rt; }
static uint32_t enc_mrs_cntvct(unsigned rt) { return 0xd53be040u | rt; }

// Xd|SP = Xn|SP + offset for -4096 <= offset <= 4096 (SP: the SP the faulting instruction saw). Flags unchanged.
static void emit_add_offset(struct arm64_insn_seq* seq, unsigned rd, unsigned rn, int64_t offset)
{
	if (rn == ARM64_REG_SP_OR_ZR)
		offset += seq->frame;
	if (offset == 4096)
		arm64_insn_emit(seq, 0x91400400u | (rn << 5) | rd); // ADD Xd, Xn, #1, LSL #12
	else if (offset == -4096)
		arm64_insn_emit(seq, 0xd1400400u | (rn << 5) | rd); // SUB Xd, Xn, #1, LSL #12
	else if (offset > -4096 && offset < 4096)
		arm64_insn_emit_address(seq, rd, rn, offset - (rn == ARM64_REG_SP_OR_ZR ? seq->frame : 0));
	else
		seq->overflow = true;
}

// ---- helpers for the emulations --------------------------------------------------------------------------------

#define FLAG_N 0x80000000u
#define FLAG_Z 0x40000000u
#define FLAG_C 0x20000000u
#define FLAG_V 0x10000000u

static uint64_t ror64(uint64_t value, unsigned shift)
{
	shift &= 63;
	return shift == 0 ? value : (value >> shift) | (value << (64 - shift));
}

static bool next_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_FlagM: CFINV, RMIF, SETF8, SETF16 ---------------------------------------------------------------------
// The replacements read NZCV into a scratch register, compute the new flags there and write them back; the
// scratch registers are saved without NZCV (restoring it would undo the result).

// CFINV: C = NOT C
static bool cfinv_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned s = arm64_insn_scratch(0);
	arm64_insn_save(seq, 1u << s, false);
	arm64_insn_emit(seq, arm64_enc_mrs_nzcv(s));
	arm64_insn_emit(seq, enc_eor_w_bit29(s, s));
	arm64_insn_emit(seq, arm64_enc_msr_nzcv(s));
	arm64_insn_restore(seq);
	return true;
}

static bool cfinv_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	arm64_insn_set_nzcv(state, arm64_insn_nzcv(state) ^ FLAG_C);
	state->regs->pc += 4;
	return true;
}

// RMIF Xn, #shift, #mask: 1 0 1 11010000 imm6 00001 Rn 0 mask. Rotates Xn right by shift and copies its bits 3-0
// into those of N, Z, C, V that mask (bits 3-0 for N, Z, C, V) selects.
static bool rmif_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned rn = arm64_insn_rn(insn);
	unsigned shift = arm64_insn_bits(insn, 15, 6);
	unsigned mask = arm64_insn_bits(insn, 0, 4);

	if (mask == 0)
	{
		arm64_insn_emit(seq, ENC_NOP);
		return true;
	}

	unsigned s = arm64_insn_scratch(1u << rn);
	unsigned f = arm64_insn_scratch((1u << rn) | (1u << s));
	arm64_insn_save(seq, (1u << s) | (1u << f), false);
	arm64_insn_emit(seq, arm64_enc_mrs_nzcv(f));
	// one bit field insert per run of set mask bits: bits j.. of the rotated value go to NZCV bits 28 + j..
	for (unsigned j = 0; j < 4;)
	{
		if (!(mask & (1u << j)))
		{
			j++;
			continue;
		}
		unsigned width = 0;
		while (j + width < 4 && (mask & (1u << (j + width))))
			width++;
		arm64_insn_emit(seq, enc_extr_x(s, rn, rn, (shift + j) & 63));
		arm64_insn_emit(seq, enc_bfi_w(f, s, 28 + j, width));
		j += width;
	}
	arm64_insn_emit(seq, arm64_enc_msr_nzcv(f));
	arm64_insn_restore(seq);
	return true;
}

static bool rmif_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	uint64_t value = ror64(arm64_insn_xreg(state, arm64_insn_rn(insn)), arm64_insn_bits(insn, 15, 6));
	uint32_t mask = arm64_insn_bits(insn, 0, 4) << 28;
	uint32_t bits = (uint32_t) (value & 0xf) << 28;

	arm64_insn_set_nzcv(state, (arm64_insn_nzcv(state) & ~mask) | (bits & mask));
	state->regs->pc += 4;
	return true;
}

// SETF8 Wn / SETF16 Wn: 0 0 1 11010000 000000 sz 0010 Rn 0 1101. With bits = 8 << sz: N = Wn<bits-1>,
// Z = (Wn<bits-1:0> == 0), V = Wn<bits> XOR Wn<bits-1>; C unchanged.
//
// With x = Wn << (31 - bits) (so that Wn<bits> is bit 31), ADDS x + x sets N, Z and V just so: the sum is
// Wn<bits-1:0> << (32 - bits), and the addition overflows exactly when bits 31 and 30 of x differ. Its C is
// replaced by the old one.
static bool setf_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned rn = arm64_insn_rn(insn);
	unsigned bits = 8u << arm64_insn_bits(insn, 14, 1);
	unsigned s = arm64_insn_scratch(1u << rn);
	unsigned f = arm64_insn_scratch((1u << rn) | (1u << s));

	arm64_insn_save(seq, (1u << s) | (1u << f), false);
	arm64_insn_emit(seq, arm64_enc_mrs_nzcv(f));
	arm64_insn_emit(seq, enc_lsl_w(s, rn, 31 - bits));
	arm64_insn_emit(seq, enc_adds_w(s, s, s));
	arm64_insn_emit(seq, arm64_enc_mrs_nzcv(s));
	arm64_insn_emit(seq, enc_lsr_w(f, f, 29));
	arm64_insn_emit(seq, enc_bfi_w(s, f, 29, 1));
	arm64_insn_emit(seq, arm64_enc_msr_nzcv(s));
	arm64_insn_restore(seq);
	return true;
}

static bool setf_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	unsigned bits = 8u << arm64_insn_bits(insn, 14, 1);
	uint32_t value = (uint32_t) arm64_insn_xreg(state, arm64_insn_rn(insn));
	uint32_t top = (value >> (bits - 1)) & 1;
	uint32_t nzcv = arm64_insn_nzcv(state) & FLAG_C;

	if (top)
		nzcv |= FLAG_N;
	if ((value & ((1u << bits) - 1)) == 0)
		nzcv |= FLAG_Z;
	if (((value >> bits) & 1) != top)
		nzcv |= FLAG_V;
	arm64_insn_set_nzcv(state, nzcv);
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_FlagM2: AXFLAG, XAFLAG --------------------------------------------------------------------------------
// The new NZCV depends on few of the old flags: the replacements look it up in a table of nibbles, a constant
// indexed by the old flags.
//   AXFLAG: N = 0, Z = Z OR V, C = C AND NOT V, V = 0. Index Z:C:V (NZCV bits 30-28).
//   XAFLAG: N = NOT C AND NOT Z, Z = Z AND C, C = C OR Z, V = NOT C AND Z. Index Z:C (NZCV bits 30-29).

#define AXFLAG_TABLE 0x46444240u
#define XAFLAG_TABLE 0x00006328u

static void flag_table_replace(struct arm64_insn_seq* seq, unsigned lsb, unsigned width, uint32_t table)
{
	unsigned s = arm64_insn_scratch(0);
	unsigned t = arm64_insn_scratch(1u << s);

	arm64_insn_save(seq, (1u << s) | (1u << t), false);
	arm64_insn_emit(seq, arm64_enc_mrs_nzcv(s));
	arm64_insn_emit(seq, enc_ubfx_w(s, s, lsb, width));
	arm64_insn_emit(seq, enc_lsl_w(s, s, 2));
	arm64_insn_emit(seq, enc_movz_w(t, table & 0xffff, 0));
	if (table >> 16)
		arm64_insn_emit(seq, enc_movk_w(t, table >> 16, 1));
	arm64_insn_emit(seq, enc_lsrv_w(t, t, s));
	arm64_insn_emit(seq, enc_lsl_w(t, t, 28));
	arm64_insn_emit(seq, arm64_enc_msr_nzcv(t));
	arm64_insn_restore(seq);
}

static bool axflag_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	flag_table_replace(seq, 28, 3, AXFLAG_TABLE);
	return true;
}

static bool xaflag_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	flag_table_replace(seq, 29, 2, XAFLAG_TABLE);
	return true;
}

static bool axflag_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	uint32_t nzcv = arm64_insn_nzcv(state);
	bool z = nzcv & FLAG_Z, c = nzcv & FLAG_C, v = nzcv & FLAG_V;

	arm64_insn_set_nzcv(state, ((z || v) ? FLAG_Z : 0) | ((c && !v) ? FLAG_C : 0));
	state->regs->pc += 4;
	return true;
}

static bool xaflag_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	uint32_t nzcv = arm64_insn_nzcv(state);
	bool z = nzcv & FLAG_Z, c = nzcv & FLAG_C;

	arm64_insn_set_nzcv(state, ((!c && !z) ? FLAG_N : 0) | ((z && c) ? FLAG_Z : 0) | ((c || z) ? FLAG_C : 0) |
			((!c && z) ? FLAG_V : 0));
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_SB: SB -------------------------------------------------------------------------------------------------
// DSB SY; ISB: no later instruction runs, speculatively or not, before all earlier ones have completed. This is
// what Linux uses for a speculation barrier on CPUs without SB (with DSB NSH; SY is stronger).

static bool sb_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	arm64_insn_emit(seq, ENC_DSB_SY);
	arm64_insn_emit(seq, ENC_ISB);
	return true;
}

static bool sb_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	__asm__ volatile("dsb sy\n\tisb" : : : "memory");
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_DIT: MSR DIT, #imm; MSR DIT, Xt; MRS Xt, DIT ------------------------------------------------------------
// The host has no DIT: writes do nothing, and DIT reads as 0.

static bool nop_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	arm64_insn_emit(seq, ENC_NOP);
	return true;
}

static bool mrs_dit_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	arm64_insn_emit(seq, enc_movz_x0(arm64_insn_rt(insn)));
	return true;
}

static bool mrs_dit_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	arm64_insn_set_xreg(state, arm64_insn_rt(insn), 0);
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_DPB, FEAT_DPB2: DC CVAP, DC CVADP -------------------------------------------------------------------------
// DC CVAC with the same address: a clean to the point of coherency, the strongest clean an Armv8.0 host has.

static bool dc_cvap_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	arm64_insn_emit(seq, enc_dc_cvac(arm64_insn_rt(insn)));
	return true;
}

static bool dc_cvap_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	__asm__ volatile("dc cvac, %0" : : "r"(arm64_insn_xreg(state, arm64_insn_rt(insn))) : "memory");
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_ECV: MRS Xt, CNTVCTSS_EL0; MRS Xt, CNTPCTSS_EL0 ----------------------------------------------------------
// ISB; MRS Xt, CNTVCT_EL0 (the ISB keeps the read from happening before earlier instructions, as the
// self-synchronized registers do).

static bool cntss_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	arm64_insn_emit(seq, ENC_ISB);
	arm64_insn_emit(seq, enc_mrs_cntvct(arm64_insn_rt(insn)));
	return true;
}

static bool cntss_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	uint64_t count;
	__asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(count) : : "memory");
	arm64_insn_set_xreg(state, arm64_insn_rt(insn), count);
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_WFxT: WFET Xt, WFIT Xt -----------------------------------------------------------------------------------
// A wait may end at any time for no reason, so not waiting at all is a correct implementation: NOP.

// ---- FEAT_PAuth: PAC*, AUT*, XPAC*, PACGA ------------------------------------------------------------------------
// PAC* Xd, Xn|SP / AUT* Xd, Xn|SP: 1 1 0 11010110 00001 00 Z AUT D key Rn Rd, the Z forms (modifier 0) with Rn
// 11111; XPACI/XPACD Xd: 1 1 0 11010110 00001 01000 D 11111 Rd. With nothing ever signed, all of them leave Xd as
// it is.
//
// PACGA Xd, Xn, Xm|SP: 1 0 0 11010110 Rm 001100 Rn Rd writes a 32-bit code of Xn and Xm into Xd<63:32> and zeros
// below. No pointer carries it, so any deterministic value is a consistent implementation: 0.

static bool pacga_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	arm64_insn_emit(seq, enc_movz_x0(arm64_insn_rt(insn)));
	return true;
}

static bool pacga_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	arm64_insn_set_xreg(state, arm64_insn_rt(insn), 0);
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_PAuth: BRAA, BRAB, BRAAZ, BRABZ, BLRAA, BLRAB, BLRAAZ, BLRABZ, RETAA, RETAB -------------------------
// 1101011 Z 0 op 11111 00001 M Rn Rm: op 00 BRA*, 01 BLRA*, 10 RETA* (Rn and Rm 11111); Z 0: Rm 11111. The
// branch goes to Xn (X30 for RETA*) as it is: BR, BLR or RET, written in place (in a stub, BLR would link to the
// stub).

static bool bra_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned op = arm64_insn_bits(insn, 21, 2);
	unsigned rn = arm64_insn_rn(insn);

	arm64_insn_emit(seq, op == 0 ? enc_br(rn) : op == 1 ? enc_blr(rn) : ENC_RET);
	return true;
}

static bool bra_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	unsigned op = arm64_insn_bits(insn, 21, 2);
	uint64_t target = op == 2 ? state->regs->regs[30] : arm64_insn_xreg(state, arm64_insn_rn(insn));

	if (op == 1)
		state->regs->regs[30] = state->regs->pc + 4;
	state->regs->pc = target;
	return true;
}

// ---- FEAT_PAuth: LDRAA, LDRAB ----------------------------------------------------------------------------------
// 11111000 M S 1 imm9 W 1 Rn Rt: loads Xt from Xn|SP + (S:imm9 sign-extended) * 8 (-4096 to 4088); W: pre-index,
// the address is written back to Xn|SP. Without authentication, an LDR from the same address.

static bool ldra_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned rt = arm64_insn_rt(insn);
	unsigned rn = arm64_insn_rn(insn);
	bool wback = arm64_insn_bits(insn, 11, 1);
	int64_t offset = arm64_insn_sbits((arm64_insn_bits(insn, 22, 1) << 9) | arm64_insn_bits(insn, 12, 9), 0, 10) * 8;

	if (wback)
	{
		// Rt == Rn (but not 31) is CONSTRAINED UNPREDICTABLE; LDR pre-index is too, so then the loaded value
		// wins, as in the emulation
		if (offset >= -256 && offset < 256 && rt != rn)
		{
			arm64_insn_emit(seq, enc_ldr_x_pre(rt, rn, (int32_t) offset));
		}
		else
		{
			emit_add_offset(seq, rn, rn, offset);
			arm64_insn_emit(seq, arm64_enc_ldr_x(rt, rn, 0));
		}
	}
	else if (offset >= 0)
	{
		arm64_insn_emit(seq, arm64_enc_ldr_x(rt, rn, (uint32_t) offset));
	}
	else if (offset >= -256)
	{
		arm64_insn_emit(seq, enc_ldur_x(rt, rn, (int32_t) offset));
	}
	else if (rt != ARM64_REG_SP_OR_ZR)
	{
		// the destination holds the address until the load replaces it (also when it is the base)
		emit_add_offset(seq, rt, rn, offset);
		arm64_insn_emit(seq, arm64_enc_ldr_x(rt, rt, 0));
	}
	else
	{
		// a load into the zero register: the address needs a scratch register
		unsigned s = arm64_insn_scratch(1u << rn);
		arm64_insn_save(seq, 1u << s, false);
		emit_add_offset(seq, s, rn, offset);
		arm64_insn_emit(seq, arm64_enc_ldr_x(ARM64_REG_SP_OR_ZR, s, 0));
		arm64_insn_restore(seq);
	}
	return true;
}

static bool ldra_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	struct linux_gregset* regs = state->regs;
	unsigned rt = arm64_insn_rt(insn);
	unsigned rn = arm64_insn_rn(insn);
	int64_t offset = arm64_insn_sbits((arm64_insn_bits(insn, 22, 1) << 9) | arm64_insn_bits(insn, 12, 9), 0, 10) * 8;
	uint64_t address = arm64_insn_base(state, rn) + (uint64_t) offset;
	uint64_t value = *(const volatile uint64_t*) address;

	if (arm64_insn_bits(insn, 11, 1))
	{
		if (rn == ARM64_REG_SP_OR_ZR)
			regs->sp = address;
		else
			regs->regs[rn] = address;
	}
	arm64_insn_set_xreg(state, rt, value);
	regs->pc += 4;
	return true;
}

// ---- the table -------------------------------------------------------------------------------------------------

#define PAC_MASK 0xfffffc00u
#define PACZ_MASK 0xffffffe0u
#define BRA_MASK 0xfffffc00u
#define BRAZ_MASK 0xfffffc1fu
#define LDRA_MASK 0xffa00c00u
#define RT_MASK 0xffffffe0u

// ---- FEAT_LOR: LDLAR{B,H} Wt / LDLAR Xt, STLLR{B,H} Wt / STLLR Xt, [Xn|SP] -------------------------------------
// size 001000 1 L 0 11111 0 11111 Rn Rt: LoadLOAcquire / StoreLORelease. Without LORegions the ordering they give is
// that of LDAR*/STLR* (size 001000 1 L 0 11111 1 11111 Rn Rt), which is stronger.

static bool lor_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	// the same word with o0 (bit 15) set
	arm64_insn_emit(seq, insn | (1u << 15));
	return true;
}

static bool lor_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	unsigned size = arm64_insn_bits(insn, 30, 2);
	uint64_t address = arm64_insn_base(state, arm64_insn_rn(insn));
	unsigned rt = arm64_insn_rt(insn);

	if (insn & (1u << 22))
	{
		uint64_t value;
		switch (size)
		{
			case 0: value = __atomic_load_n((const volatile uint8_t*) address, __ATOMIC_ACQUIRE); break;
			case 1: value = __atomic_load_n((const volatile uint16_t*) address, __ATOMIC_ACQUIRE); break;
			case 2: value = __atomic_load_n((const volatile uint32_t*) address, __ATOMIC_ACQUIRE); break;
			default: value = __atomic_load_n((const volatile uint64_t*) address, __ATOMIC_ACQUIRE); break;
		}
		arm64_insn_set_xreg(state, rt, value);
	}
	else
	{
		uint64_t value = arm64_insn_xreg(state, rt);
		switch (size)
		{
			case 0: __atomic_store_n((volatile uint8_t*) address, (uint8_t) value, __ATOMIC_RELEASE); break;
			case 1: __atomic_store_n((volatile uint16_t*) address, (uint16_t) value, __ATOMIC_RELEASE); break;
			case 2: __atomic_store_n((volatile uint32_t*) address, (uint32_t) value, __ATOMIC_RELEASE); break;
			default: __atomic_store_n((volatile uint64_t*) address, value, __ATOMIC_RELEASE); break;
		}
	}
	state->regs->pc += 4;
	return true;
}

// ---- FEAT_XS: DSB <option>nXS ----------------------------------------------------------------------------------
// 11010101 00000011 0011 imm2 10 001 11111, imm2: 00 OSH, 01 NSH, 10 ISH, 11 SY. The DSB of the same domain
// (CRm = imm2:11, op2 100) waits for every access the nXS form waits for, and more.

static bool dsb_nxs_replace(uint32_t insn, struct arm64_insn_seq* seq)
{
	unsigned crm = (arm64_insn_bits(insn, 10, 2) << 2) | 3;
	arm64_insn_emit(seq, 0xd503309fu | (crm << 8));
	return true;
}

static bool dsb_nxs_emulate(uint32_t insn, struct arm64_insn_state* state)
{
	__asm__ volatile("dsb sy" : : : "memory");
	state->regs->pc += 4;
	return true;
}

const struct arm64_insn_entry arm64_insn_table_misc[] = {
	{ 0xffffffffu, 0xd500401fu, "CFINV", "FEAT_FlagM", cfinv_replace, cfinv_emulate },
	{ 0xffe07c10u, 0xba000400u, "RMIF", "FEAT_FlagM", rmif_replace, rmif_emulate },
	{ 0xfffffc1fu, 0x3a00080du, "SETF8", "FEAT_FlagM", setf_replace, setf_emulate },
	{ 0xfffffc1fu, 0x3a00480du, "SETF16", "FEAT_FlagM", setf_replace, setf_emulate },
	{ 0xffffffffu, 0xd500405fu, "AXFLAG", "FEAT_FlagM2", axflag_replace, axflag_emulate },
	{ 0xffffffffu, 0xd500403fu, "XAFLAG", "FEAT_FlagM2", xaflag_replace, xaflag_emulate },

	{ 0xffffffffu, 0xd50330ffu, "SB", "FEAT_SB", sb_replace, sb_emulate },

	{ 0xfffffeffu, 0xd503405fu, "MSR DIT, #imm", "FEAT_DIT", nop_replace, next_emulate },
	{ RT_MASK, 0xd51b42a0u, "MSR DIT, Xt", "FEAT_DIT", nop_replace, next_emulate },
	{ RT_MASK, 0xd53b42a0u, "MRS Xt, DIT", "FEAT_DIT", mrs_dit_replace, mrs_dit_emulate },

	{ RT_MASK, 0xd50b7c20u, "DC CVAP", "FEAT_DPB", dc_cvap_replace, dc_cvap_emulate },
	{ RT_MASK, 0xd50b7d20u, "DC CVADP", "FEAT_DPB2", dc_cvap_replace, dc_cvap_emulate },

	{ RT_MASK, 0xd53be0c0u, "MRS Xt, CNTVCTSS_EL0", "FEAT_ECV", cntss_replace, cntss_emulate },
	{ RT_MASK, 0xd53be0a0u, "MRS Xt, CNTPCTSS_EL0", "FEAT_ECV", cntss_replace, cntss_emulate },

	{ RT_MASK, 0xd5031000u, "WFET", "FEAT_WFxT", nop_replace, next_emulate },
	{ RT_MASK, 0xd5031020u, "WFIT", "FEAT_WFxT", nop_replace, next_emulate },

	{ PAC_MASK, 0xdac10000u, "PACIA", "FEAT_PAuth", nop_replace, next_emulate },
	{ PAC_MASK, 0xdac10400u, "PACIB", "FEAT_PAuth", nop_replace, next_emulate },
	{ PAC_MASK, 0xdac10800u, "PACDA", "FEAT_PAuth", nop_replace, next_emulate },
	{ PAC_MASK, 0xdac10c00u, "PACDB", "FEAT_PAuth", nop_replace, next_emulate },
	{ PAC_MASK, 0xdac11000u, "AUTIA", "FEAT_PAuth", nop_replace, next_emulate },
	{ PAC_MASK, 0xdac11400u, "AUTIB", "FEAT_PAuth", nop_replace, next_emulate },
	{ PAC_MASK, 0xdac11800u, "AUTDA", "FEAT_PAuth", nop_replace, next_emulate },
	{ PAC_MASK, 0xdac11c00u, "AUTDB", "FEAT_PAuth", nop_replace, next_emulate },
	{ PACZ_MASK, 0xdac123e0u, "PACIZA", "FEAT_PAuth", nop_replace, next_emulate },
	{ PACZ_MASK, 0xdac127e0u, "PACIZB", "FEAT_PAuth", nop_replace, next_emulate },
	{ PACZ_MASK, 0xdac12be0u, "PACDZA", "FEAT_PAuth", nop_replace, next_emulate },
	{ PACZ_MASK, 0xdac12fe0u, "PACDZB", "FEAT_PAuth", nop_replace, next_emulate },
	{ PACZ_MASK, 0xdac133e0u, "AUTIZA", "FEAT_PAuth", nop_replace, next_emulate },
	{ PACZ_MASK, 0xdac137e0u, "AUTIZB", "FEAT_PAuth", nop_replace, next_emulate },
	{ PACZ_MASK, 0xdac13be0u, "AUTDZA", "FEAT_PAuth", nop_replace, next_emulate },
	{ PACZ_MASK, 0xdac13fe0u, "AUTDZB", "FEAT_PAuth", nop_replace, next_emulate },
	{ PACZ_MASK, 0xdac143e0u, "XPACI", "FEAT_PAuth", nop_replace, next_emulate },
	{ PACZ_MASK, 0xdac147e0u, "XPACD", "FEAT_PAuth", nop_replace, next_emulate },
	{ 0xffe0fc00u, 0x9ac03000u, "PACGA", "FEAT_PAuth", pacga_replace, pacga_emulate },

	{ BRA_MASK, 0xd71f0800u, "BRAA", "FEAT_PAuth", bra_replace, bra_emulate },
	{ BRA_MASK, 0xd71f0c00u, "BRAB", "FEAT_PAuth", bra_replace, bra_emulate },
	{ BRAZ_MASK, 0xd61f081fu, "BRAAZ", "FEAT_PAuth", bra_replace, bra_emulate },
	{ BRAZ_MASK, 0xd61f0c1fu, "BRABZ", "FEAT_PAuth", bra_replace, bra_emulate },
	{ BRA_MASK, 0xd73f0800u, "BLRAA", "FEAT_PAuth", bra_replace, bra_emulate },
	{ BRA_MASK, 0xd73f0c00u, "BLRAB", "FEAT_PAuth", bra_replace, bra_emulate },
	{ BRAZ_MASK, 0xd63f081fu, "BLRAAZ", "FEAT_PAuth", bra_replace, bra_emulate },
	{ BRAZ_MASK, 0xd63f0c1fu, "BLRABZ", "FEAT_PAuth", bra_replace, bra_emulate },
	{ 0xffffffffu, 0xd65f0bffu, "RETAA", "FEAT_PAuth", bra_replace, bra_emulate },
	{ 0xffffffffu, 0xd65f0fffu, "RETAB", "FEAT_PAuth", bra_replace, bra_emulate },

	{ LDRA_MASK, 0xf8200400u, "LDRAA (offset)", "FEAT_PAuth", ldra_replace, ldra_emulate },
	{ LDRA_MASK, 0xf8200c00u, "LDRAA (pre-index)", "FEAT_PAuth", ldra_replace, ldra_emulate },
	{ LDRA_MASK, 0xf8a00400u, "LDRAB (offset)", "FEAT_PAuth", ldra_replace, ldra_emulate },
	{ LDRA_MASK, 0xf8a00c00u, "LDRAB (pre-index)", "FEAT_PAuth", ldra_replace, ldra_emulate },
	{ 0x3ffffc00u, 0x08df7c00u, "LDLAR (B/H/32/64)", "FEAT_LOR", lor_replace, lor_emulate },
	{ 0x3ffffc00u, 0x089f7c00u, "STLLR (B/H/32/64)", "FEAT_LOR", lor_replace, lor_emulate },
	{ 0xfffff3ffu, 0xd503323fu, "DSB nXS", "FEAT_XS", dsb_nxs_replace, dsb_nxs_emulate },
};

const unsigned arm64_insn_table_misc_count = sizeof(arm64_insn_table_misc) / sizeof(arm64_insn_table_misc[0]);

#endif // arm64
