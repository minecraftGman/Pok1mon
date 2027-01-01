/* LR35902 instructions.
 *
 * One function with a handler per opcode, reached through a single shared dispatch
 * point. The PS1's R3000 has no branch predictor and only 4 KiB of direct-mapped
 * instruction cache, so sharing code beats the usual trick of repeating the dispatch in
 * every handler. All emulated registers stay in host registers for the whole run.
 *
 * Flags are kept as the values they derive from: Z is (zero == 0), carry is 0 or 1, and
 * half carry/subtract, which only DAA and PUSH AF ever look at, go to the scratchpad. */
#include "gb_internal.h"

#define FETCH() (*pc++)
#define PC16() ((uint32_t)(pc - hot->pc_base) & 0xFFFF)

/* Bus reads. Hardware registers see the access `lead` cycles into the instruction:
 * its last machine cycle. */
#define READ(dst, addr, lead) do { \
	uint32_t a_ = (addr); \
	const uint8_t *p_ = hot->rd[a_ >> 12]; \
	if (__builtin_expect(p_ != 0, 1)) (dst) = p_[a_]; \
	else { hot->cyc = cyc - (lead); (dst) = gb_slow_read(gb, a_); } \
} while (0)

#define NEXT(n) do { cyc -= (n); goto next; } while (0)
/* Finish by writing `val` to `addr`. */
#define WRITE_NEXT(address, value, n) do { addr = (address); val = (value); cyc -= (n); goto write; } while (0)
/* Finish by pushing `val`. */
#define PUSH_NEXT(value, n) do { val = (value); cyc -= (n); goto push; } while (0)
/* Finish by continuing at `addr`. */
#define JUMP_NEXT(address, n) do { addr = (address); cyc -= (n); goto jump; } while (0)

#define IMM16(dst) do { (dst) = pc[0] | (uint32_t)pc[1] << 8; pc += 2; } while (0)

#define FLAGS() ((zero ? 0u : 0x80u) | hot->sub | (hot->half & 0x10) << 1 | carry << 4)

void gb_cpu_run(GbEmu *gb) {
	register const uint8_t *pc;
	register uint32_t a, bc, de, hl, sp, zero, carry;
	register int32_t cyc;
	register GbHot *const hot = HOT;
	uint32_t addr, val, t;

	static const void *const handlers[256] = {
		&&op_00, &&op_01, &&op_02, &&op_03, &&op_04, &&op_05, &&op_06, &&op_07,
		&&op_08, &&op_09, &&op_0a, &&op_0b, &&op_0c, &&op_0d, &&op_0e, &&op_0f,
		&&op_10, &&op_11, &&op_12, &&op_13, &&op_14, &&op_15, &&op_16, &&op_17,
		&&op_18, &&op_19, &&op_1a, &&op_1b, &&op_1c, &&op_1d, &&op_1e, &&op_1f,
		&&op_20, &&op_21, &&op_22, &&op_23, &&op_24, &&op_25, &&op_26, &&op_27,
		&&op_28, &&op_29, &&op_2a, &&op_2b, &&op_2c, &&op_2d, &&op_2e, &&op_2f,
		&&op_30, &&op_31, &&op_32, &&op_33, &&op_34, &&op_35, &&op_36, &&op_37,
		&&op_38, &&op_39, &&op_3a, &&op_3b, &&op_3c, &&op_3d, &&op_3e, &&op_3f,
		&&op_40, &&op_41, &&op_42, &&op_43, &&op_44, &&op_45, &&op_46, &&op_47,
		&&op_48, &&op_49, &&op_4a, &&op_4b, &&op_4c, &&op_4d, &&op_4e, &&op_4f,
		&&op_50, &&op_51, &&op_52, &&op_53, &&op_54, &&op_55, &&op_56, &&op_57,
		&&op_58, &&op_59, &&op_5a, &&op_5b, &&op_5c, &&op_5d, &&op_5e, &&op_5f,
		&&op_60, &&op_61, &&op_62, &&op_63, &&op_64, &&op_65, &&op_66, &&op_67,
		&&op_68, &&op_69, &&op_6a, &&op_6b, &&op_6c, &&op_6d, &&op_6e, &&op_6f,
		&&op_70, &&op_71, &&op_72, &&op_73, &&op_74, &&op_75, &&op_76, &&op_77,
		&&op_78, &&op_79, &&op_7a, &&op_7b, &&op_7c, &&op_7d, &&op_7e, &&op_7f,
		&&op_80, &&op_81, &&op_82, &&op_83, &&op_84, &&op_85, &&op_86, &&op_87,
		&&op_88, &&op_89, &&op_8a, &&op_8b, &&op_8c, &&op_8d, &&op_8e, &&op_8f,
		&&op_90, &&op_91, &&op_92, &&op_93, &&op_94, &&op_95, &&op_96, &&op_97,
		&&op_98, &&op_99, &&op_9a, &&op_9b, &&op_9c, &&op_9d, &&op_9e, &&op_9f,
		&&op_a0, &&op_a1, &&op_a2, &&op_a3, &&op_a4, &&op_a5, &&op_a6, &&op_a7,
		&&op_a8, &&op_a9, &&op_aa, &&op_ab, &&op_ac, &&op_ad, &&op_ae, &&op_af,
		&&op_b0, &&op_b1, &&op_b2, &&op_b3, &&op_b4, &&op_b5, &&op_b6, &&op_b7,
		&&op_b8, &&op_b9, &&op_ba, &&op_bb, &&op_bc, &&op_bd, &&op_be, &&op_bf,
		&&op_c0, &&op_c1, &&op_c2, &&op_c3, &&op_c4, &&op_c5, &&op_c6, &&op_c7,
		&&op_c8, &&op_c9, &&op_ca, &&op_cb, &&op_cc, &&op_cd, &&op_ce, &&op_cf,
		&&op_d0, &&op_d1, &&op_d2, &&op_d3, &&op_d4, &&op_d5, &&op_d6, &&op_d7,
		&&op_d8, &&op_d9, &&op_da, &&op_db, &&op_dc, &&op_dd, &&op_de, &&op_df,
		&&op_e0, &&op_e1, &&op_e2, &&op_e3, &&op_e4, &&op_e5, &&op_e6, &&op_e7,
		&&op_e8, &&op_e9, &&op_ea, &&op_eb, &&op_ec, &&op_ed, &&op_ee, &&op_ef,
		&&op_f0, &&op_f1, &&op_f2, &&op_f3, &&op_f4, &&op_f5, &&op_f6, &&op_f7,
		&&op_f8, &&op_f9, &&op_fa, &&op_fb, &&op_fc, &&op_fd, &&op_fe, &&op_ff,
	};

	if (!gb) { /* gb_cpu_init */
		for (t = 0; t < 256; t++)
			HOT->op[t] = (__typeof__(HOT->op[0]))((const char *)handlers[t] - (const char *)&&first);
		return;
	}

	a = gb->af >> 8;
	zero = !(gb->af & 0x80);
	carry = (gb->af >> 4) & 1;
	hot->sub = gb->af & 0x40;
	hot->half = (gb->af & 0x20) >> 1;
	bc = gb->bc; de = gb->de; hl = gb->hl; sp = gb->sp;
	cyc = hot->cyc;
	addr = gb->pc;
	goto jump;

	/* Shared tails. These, the dispatch, and whatever handlers the game's inner loop
	 * uses are what has to fit in the instruction cache together. */
push:
	sp = (sp - 2) & 0xFFFF;
	{
		uint8_t *p = hot->wr[sp >> 12];
		if (__builtin_expect(p != 0 && (sp & 0xFFF) != 0xFFF, 1)) {
			p += sp;
			p[0] = (uint8_t)val;
			p[1] = (uint8_t)(val >> 8);
			goto next;
		}
		hot->cyc = cyc;
		gb_emu_write(gb, (uint16_t)(sp + 1), (uint8_t)(val >> 8));
		gb_emu_write(gb, (uint16_t)sp, (uint8_t)val);
		cyc = hot->cyc;
	}
	goto next;

call: /* push the return address `val`, then jump to `addr` */
	sp = (sp - 2) & 0xFFFF;
	{
		uint8_t *p = hot->wr[sp >> 12];
		if (__builtin_expect(p != 0 && (sp & 0xFFF) != 0xFFF, 1)) {
			p += sp;
			p[0] = (uint8_t)val;
			p[1] = (uint8_t)(val >> 8);
		} else {
			hot->cyc = cyc;
			gb_emu_write(gb, (uint16_t)(sp + 1), (uint8_t)(val >> 8));
			gb_emu_write(gb, (uint16_t)sp, (uint8_t)val);
			cyc = hot->cyc;
		}
	}
jump:
	{
		const uint8_t *p = hot->rd[addr >> 12];
		if (__builtin_expect(p == 0, 0)) {
			/* HRAM, where OAM DMA routines live. Nothing sane runs from the other
			 * unmapped areas; just keep the pointer inside the ROM. */
			p = addr >= 0xFF00 ? gb->io - 0xFF00 : gb->rom - (addr & 0xF000);
		}
		hot->pc_base = p;
		pc = p + addr;
	}
	goto next;

write:
	{
		uint8_t *p = hot->wr[addr >> 12];
		if (__builtin_expect(p != 0, 1)) {
			p[addr] = (uint8_t)val;
			goto next;
		}
		t = PC16();
		hot->cyc = cyc + 4; /* the write is the instruction's last machine cycle */
		gb_slow_write(gb, addr, val);
		cyc = hot->cyc - 4;
		if (addr < 0x4000 && t >= 0x4000 && t < 0x8000) {
			/* Code in switchable ROM just switched itself out. */
			hot->pc_base = hot->rd[4];
			pc = hot->pc_base + t;
		}
	}

next:
	if (cyc <= 0) goto leave;
first:
	goto *((const char *)&&first + hot->op[*pc++]);

op_00: NEXT(4);
op_01: IMM16(bc); NEXT(12);
op_03: bc = (bc + 1) & 0xFFFF; NEXT(8);
op_0b: bc = (bc - 1) & 0xFFFF; NEXT(8);
op_09: val = bc; goto add_hl;
op_11: IMM16(de); NEXT(12);
op_13: de = (de + 1) & 0xFFFF; NEXT(8);
op_1b: de = (de - 1) & 0xFFFF; NEXT(8);
op_19: val = de; goto add_hl;
op_21: IMM16(hl); NEXT(12);
op_23: hl = (hl + 1) & 0xFFFF; NEXT(8);
op_2b: hl = (hl - 1) & 0xFFFF; NEXT(8);
op_29: val = hl; goto add_hl;
op_31: IMM16(sp); NEXT(12);
op_33: sp = (sp + 1) & 0xFFFF; NEXT(8);
op_3b: sp = (sp - 1) & 0xFFFF; NEXT(8);
op_39: val = sp; goto add_hl;
add_hl:
	t = hl + val;
	hot->half = ((hl ^ val ^ t) >> 8) & 0x10;
	hot->sub = 0;
	carry = t >> 16;
	hl = t & 0xFFFF;
	NEXT(8);
op_02: WRITE_NEXT(bc, a, 8);
op_12: WRITE_NEXT(de, a, 8);
op_22: addr = hl; hl = (hl + 1) & 0xFFFF; WRITE_NEXT(addr, a, 8);
op_32: addr = hl; hl = (hl - 1) & 0xFFFF; WRITE_NEXT(addr, a, 8);
op_0a: READ(a, bc, 4); NEXT(8);
op_1a: READ(a, de, 4); NEXT(8);
op_2a: READ(a, hl, 4); hl = (hl + 1) & 0xFFFF; NEXT(8);
op_3a: READ(a, hl, 4); hl = (hl - 1) & 0xFFFF; NEXT(8);
op_04: t = (bc >> 8); zero = (t + 1) & 0xFF; bc = (bc & 0xFF) | (zero) << 8; goto inc_flags;
op_05: t = (bc >> 8); zero = (t - 1) & 0xFF; bc = (bc & 0xFF) | (zero) << 8; goto dec_flags;
op_06: t = FETCH(); bc = (bc & 0xFF) | (t) << 8; NEXT(8);
op_0c: t = (bc & 0xFF); zero = (t + 1) & 0xFF; bc = (bc & 0xFF00) | (zero); goto inc_flags;
op_0d: t = (bc & 0xFF); zero = (t - 1) & 0xFF; bc = (bc & 0xFF00) | (zero); goto dec_flags;
op_0e: t = FETCH(); bc = (bc & 0xFF00) | (t); NEXT(8);
op_14: t = (de >> 8); zero = (t + 1) & 0xFF; de = (de & 0xFF) | (zero) << 8; goto inc_flags;
op_15: t = (de >> 8); zero = (t - 1) & 0xFF; de = (de & 0xFF) | (zero) << 8; goto dec_flags;
op_16: t = FETCH(); de = (de & 0xFF) | (t) << 8; NEXT(8);
op_1c: t = (de & 0xFF); zero = (t + 1) & 0xFF; de = (de & 0xFF00) | (zero); goto inc_flags;
op_1d: t = (de & 0xFF); zero = (t - 1) & 0xFF; de = (de & 0xFF00) | (zero); goto dec_flags;
op_1e: t = FETCH(); de = (de & 0xFF00) | (t); NEXT(8);
op_24: t = (hl >> 8); zero = (t + 1) & 0xFF; hl = (hl & 0xFF) | (zero) << 8; goto inc_flags;
op_25: t = (hl >> 8); zero = (t - 1) & 0xFF; hl = (hl & 0xFF) | (zero) << 8; goto dec_flags;
op_26: t = FETCH(); hl = (hl & 0xFF) | (t) << 8; NEXT(8);
op_2c: t = (hl & 0xFF); zero = (t + 1) & 0xFF; hl = (hl & 0xFF00) | (zero); goto inc_flags;
op_2d: t = (hl & 0xFF); zero = (t - 1) & 0xFF; hl = (hl & 0xFF00) | (zero); goto dec_flags;
op_2e: t = FETCH(); hl = (hl & 0xFF00) | (t); NEXT(8);
op_3c: t = a; zero = (t + 1) & 0xFF; a = zero; goto inc_flags;
op_3d: t = a; zero = (t - 1) & 0xFF; a = zero; goto dec_flags;
op_3e: t = FETCH(); a = t; NEXT(8);
inc_flags:
	hot->half = t ^ zero;
	hot->sub = 0;
	NEXT(4);
dec_flags:
	hot->half = t ^ zero;
	hot->sub = 0x40;
	NEXT(4);
op_34: READ(t, hl, 4); zero = (t + 1) & 0xFF; hot->half = t ^ zero; hot->sub = 0; WRITE_NEXT(hl, zero, 12);
op_35: READ(t, hl, 4); zero = (t - 1) & 0xFF; hot->half = t ^ zero; hot->sub = 0x40; WRITE_NEXT(hl, zero, 12);
op_36: val = FETCH(); WRITE_NEXT(hl, val, 12);
op_07: carry = a >> 7; a = ((a << 1) | carry) & 0xFF; goto rot_a;
op_0f: carry = a & 1; a = (a >> 1) | carry << 7; goto rot_a;
op_17: t = carry; carry = a >> 7; a = ((a << 1) | t) & 0xFF; goto rot_a;
op_1f: t = carry; carry = a & 1; a = (a >> 1) | t << 7; goto rot_a;
rot_a:
	zero = 1;
	hot->half = hot->sub = 0;
	NEXT(4);
op_08: IMM16(addr); hot->cyc = cyc;
	gb_emu_write(gb, (uint16_t)addr, (uint8_t)sp);
	gb_emu_write(gb, (uint16_t)(addr + 1), (uint8_t)(sp >> 8));
	cyc = hot->cyc; NEXT(20);
op_10: pc++; NEXT(4); /* STOP: only useful for the CGB speed switch */
op_18: t = FETCH(); pc += (int8_t)t; NEXT(12);
op_20: t = FETCH(); if (zero) goto jr_taken; NEXT(8);
op_28: t = FETCH(); if (!zero) goto jr_taken; NEXT(8);
op_30: t = FETCH(); if (!carry) goto jr_taken; NEXT(8);
op_38: t = FETCH(); if (carry) goto jr_taken; NEXT(8);
jr_taken:
	pc += (int8_t)t;
	NEXT(12);
op_27: {
		uint32_t adj = 0;
		if ((hot->half & 0x10) || (!hot->sub && (a & 15) > 9)) adj = 6;
		if (carry || (!hot->sub && a > 0x99)) { adj |= 0x60; carry = 1; }
		a = (hot->sub ? a - adj : a + adj) & 0xFF;
		zero = a;
		hot->half = 0;
	}
	NEXT(4);
op_2f: a ^= 0xFF; hot->half = 0x10; hot->sub = 0x40; NEXT(4);
op_37: carry = 1; hot->half = hot->sub = 0; NEXT(4);
op_3f: carry ^= 1; hot->half = hot->sub = 0; NEXT(4);
op_40: NEXT(4);
op_41: bc = (bc & 0xFF) | ((bc & 0xFF)) << 8; NEXT(4);
op_42: bc = (bc & 0xFF) | ((de >> 8)) << 8; NEXT(4);
op_43: bc = (bc & 0xFF) | ((de & 0xFF)) << 8; NEXT(4);
op_44: bc = (bc & 0xFF) | ((hl >> 8)) << 8; NEXT(4);
op_45: bc = (bc & 0xFF) | ((hl & 0xFF)) << 8; NEXT(4);
op_46: READ(t, hl, 4); bc = (bc & 0xFF) | (t) << 8; NEXT(8);
op_47: bc = (bc & 0xFF) | (a) << 8; NEXT(4);
op_48: bc = (bc & 0xFF00) | ((bc >> 8)); NEXT(4);
op_49: NEXT(4);
op_4a: bc = (bc & 0xFF00) | ((de >> 8)); NEXT(4);
op_4b: bc = (bc & 0xFF00) | ((de & 0xFF)); NEXT(4);
op_4c: bc = (bc & 0xFF00) | ((hl >> 8)); NEXT(4);
op_4d: bc = (bc & 0xFF00) | ((hl & 0xFF)); NEXT(4);
op_4e: READ(t, hl, 4); bc = (bc & 0xFF00) | (t); NEXT(8);
op_4f: bc = (bc & 0xFF00) | (a); NEXT(4);
op_50: de = (de & 0xFF) | ((bc >> 8)) << 8; NEXT(4);
op_51: de = (de & 0xFF) | ((bc & 0xFF)) << 8; NEXT(4);
op_52: NEXT(4);
op_53: de = (de & 0xFF) | ((de & 0xFF)) << 8; NEXT(4);
op_54: de = (de & 0xFF) | ((hl >> 8)) << 8; NEXT(4);
op_55: de = (de & 0xFF) | ((hl & 0xFF)) << 8; NEXT(4);
op_56: READ(t, hl, 4); de = (de & 0xFF) | (t) << 8; NEXT(8);
op_57: de = (de & 0xFF) | (a) << 8; NEXT(4);
op_58: de = (de & 0xFF00) | ((bc >> 8)); NEXT(4);
op_59: de = (de & 0xFF00) | ((bc & 0xFF)); NEXT(4);
op_5a: de = (de & 0xFF00) | ((de >> 8)); NEXT(4);
op_5b: NEXT(4);
op_5c: de = (de & 0xFF00) | ((hl >> 8)); NEXT(4);
op_5d: de = (de & 0xFF00) | ((hl & 0xFF)); NEXT(4);
op_5e: READ(t, hl, 4); de = (de & 0xFF00) | (t); NEXT(8);
op_5f: de = (de & 0xFF00) | (a); NEXT(4);
op_60: hl = (hl & 0xFF) | ((bc >> 8)) << 8; NEXT(4);
op_61: hl = (hl & 0xFF) | ((bc & 0xFF)) << 8; NEXT(4);
op_62: hl = (hl & 0xFF) | ((de >> 8)) << 8; NEXT(4);
op_63: hl = (hl & 0xFF) | ((de & 0xFF)) << 8; NEXT(4);
op_64: NEXT(4);
op_65: hl = (hl & 0xFF) | ((hl & 0xFF)) << 8; NEXT(4);
op_66: READ(t, hl, 4); hl = (hl & 0xFF) | (t) << 8; NEXT(8);
op_67: hl = (hl & 0xFF) | (a) << 8; NEXT(4);
op_68: hl = (hl & 0xFF00) | ((bc >> 8)); NEXT(4);
op_69: hl = (hl & 0xFF00) | ((bc & 0xFF)); NEXT(4);
op_6a: hl = (hl & 0xFF00) | ((de >> 8)); NEXT(4);
op_6b: hl = (hl & 0xFF00) | ((de & 0xFF)); NEXT(4);
op_6c: hl = (hl & 0xFF00) | ((hl >> 8)); NEXT(4);
op_6d: NEXT(4);
op_6e: READ(t, hl, 4); hl = (hl & 0xFF00) | (t); NEXT(8);
op_6f: hl = (hl & 0xFF00) | (a); NEXT(4);
op_70: WRITE_NEXT(hl, (bc >> 8), 8);
op_71: WRITE_NEXT(hl, (bc & 0xFF), 8);
op_72: WRITE_NEXT(hl, (de >> 8), 8);
op_73: WRITE_NEXT(hl, (de & 0xFF), 8);
op_74: WRITE_NEXT(hl, (hl >> 8), 8);
op_75: WRITE_NEXT(hl, (hl & 0xFF), 8);
op_76: gb->halted = 1; cyc -= 4; goto leave;
op_77: WRITE_NEXT(hl, a, 8);
op_78: a = (bc >> 8); NEXT(4);
op_79: a = (bc & 0xFF); NEXT(4);
op_7a: a = (de >> 8); NEXT(4);
op_7b: a = (de & 0xFF); NEXT(4);
op_7c: a = (hl >> 8); NEXT(4);
op_7d: a = (hl & 0xFF); NEXT(4);
op_7e: READ(a, hl, 4); NEXT(8);
op_7f: NEXT(4);
op_80: val = (bc >> 8); goto add;
op_81: val = (bc & 0xFF); goto add;
op_82: val = (de >> 8); goto add;
op_83: val = (de & 0xFF); goto add;
op_84: val = (hl >> 8); goto add;
op_85: val = (hl & 0xFF); goto add;
op_86: READ(val, hl, 4); cyc -= 4; goto add;
op_87: val = a; goto add;
op_c6: val = FETCH(); cyc -= 4; goto add;
op_88: val = (bc >> 8); goto adc;
op_89: val = (bc & 0xFF); goto adc;
op_8a: val = (de >> 8); goto adc;
op_8b: val = (de & 0xFF); goto adc;
op_8c: val = (hl >> 8); goto adc;
op_8d: val = (hl & 0xFF); goto adc;
op_8e: READ(val, hl, 4); cyc -= 4; goto adc;
op_8f: val = a; goto adc;
op_ce: val = FETCH(); cyc -= 4; goto adc;
op_90: val = (bc >> 8); goto sub;
op_91: val = (bc & 0xFF); goto sub;
op_92: val = (de >> 8); goto sub;
op_93: val = (de & 0xFF); goto sub;
op_94: val = (hl >> 8); goto sub;
op_95: val = (hl & 0xFF); goto sub;
op_96: READ(val, hl, 4); cyc -= 4; goto sub;
op_97: val = a; goto sub;
op_d6: val = FETCH(); cyc -= 4; goto sub;
op_98: val = (bc >> 8); goto sbc;
op_99: val = (bc & 0xFF); goto sbc;
op_9a: val = (de >> 8); goto sbc;
op_9b: val = (de & 0xFF); goto sbc;
op_9c: val = (hl >> 8); goto sbc;
op_9d: val = (hl & 0xFF); goto sbc;
op_9e: READ(val, hl, 4); cyc -= 4; goto sbc;
op_9f: val = a; goto sbc;
op_de: val = FETCH(); cyc -= 4; goto sbc;
op_a0: val = (bc >> 8); goto and;
op_a1: val = (bc & 0xFF); goto and;
op_a2: val = (de >> 8); goto and;
op_a3: val = (de & 0xFF); goto and;
op_a4: val = (hl >> 8); goto and;
op_a5: val = (hl & 0xFF); goto and;
op_a6: READ(val, hl, 4); cyc -= 4; goto and;
op_a7: val = a; goto and;
op_e6: val = FETCH(); cyc -= 4; goto and;
op_a8: val = (bc >> 8); goto xor;
op_a9: val = (bc & 0xFF); goto xor;
op_aa: val = (de >> 8); goto xor;
op_ab: val = (de & 0xFF); goto xor;
op_ac: val = (hl >> 8); goto xor;
op_ad: val = (hl & 0xFF); goto xor;
op_ae: READ(val, hl, 4); cyc -= 4; goto xor;
op_af: val = a; goto xor;
op_ee: val = FETCH(); cyc -= 4; goto xor;
op_b0: val = (bc >> 8); goto or;
op_b1: val = (bc & 0xFF); goto or;
op_b2: val = (de >> 8); goto or;
op_b3: val = (de & 0xFF); goto or;
op_b4: val = (hl >> 8); goto or;
op_b5: val = (hl & 0xFF); goto or;
op_b6: READ(val, hl, 4); cyc -= 4; goto or;
op_b7: val = a; goto or;
op_f6: val = FETCH(); cyc -= 4; goto or;
op_b8: val = (bc >> 8); goto cp;
op_b9: val = (bc & 0xFF); goto cp;
op_ba: val = (de >> 8); goto cp;
op_bb: val = (de & 0xFF); goto cp;
op_bc: val = (hl >> 8); goto cp;
op_bd: val = (hl & 0xFF); goto cp;
op_be: READ(val, hl, 4); cyc -= 4; goto cp;
op_bf: val = a; goto cp;
op_fe: val = FETCH(); cyc -= 4; goto cp;
add:
	t = a + val;
	goto added;
adc:
	t = a + val + carry;
added:
	hot->half = a ^ val ^ t;
	hot->sub = 0;
	carry = t >> 8;
	a = zero = t & 0xFF;
	NEXT(4);
sub:
	t = a - val;
	goto subtracted;
sbc:
	t = a - val - carry;
subtracted:
	hot->half = a ^ val ^ t;
	hot->sub = 0x40;
	carry = (t >> 8) & 1;
	a = zero = t & 0xFF;
	NEXT(4);
cp:
	t = a - val;
	hot->half = a ^ val ^ t;
	hot->sub = 0x40;
	carry = (t >> 8) & 1;
	zero = t & 0xFF;
	NEXT(4);
and:
	a = zero = a & val;
	hot->half = 0x10;
	hot->sub = carry = 0;
	NEXT(4);
xor:
	a ^= val;
	goto logic_flags;
or:
	a |= val;
logic_flags:
	zero = a;
	hot->half = hot->sub = carry = 0;
	NEXT(4);
op_c0: if (zero) goto ret_taken; NEXT(8);
op_c2: if (zero) goto op_c3; pc += 2; NEXT(12);
op_c4: if (zero) goto op_cd; pc += 2; NEXT(12);
op_c8: if (!zero) goto ret_taken; NEXT(8);
op_ca: if (!zero) goto op_c3; pc += 2; NEXT(12);
op_cc: if (!zero) goto op_cd; pc += 2; NEXT(12);
op_d0: if (!carry) goto ret_taken; NEXT(8);
op_d2: if (!carry) goto op_c3; pc += 2; NEXT(12);
op_d4: if (!carry) goto op_cd; pc += 2; NEXT(12);
op_d8: if (carry) goto ret_taken; NEXT(8);
op_da: if (carry) goto op_c3; pc += 2; NEXT(12);
op_dc: if (carry) goto op_cd; pc += 2; NEXT(12);
op_c3: IMM16(t); JUMP_NEXT(t, 16);
op_cd: IMM16(addr); val = PC16(); cyc -= 24; goto call;
ret_taken:
	cyc -= 4;
op_c9: cyc -= 16; goto pop_pc;
pop_pc:
	{
		const uint8_t *p = hot->rd[sp >> 12];
		if (__builtin_expect(p != 0 && (sp & 0xFFF) != 0xFFF, 1)) {
			p += sp;
			addr = p[0] | (uint32_t)p[1] << 8;
		} else {
			hot->cyc = cyc;
			addr = gb_emu_read(gb, (uint16_t)sp);
			addr |= (uint32_t)gb_emu_read(gb, (uint16_t)(sp + 1)) << 8;
		}
		sp = (sp + 2) & 0xFFFF;
	}
	goto jump;
op_d9: gb->ime = 1;
	/* Leave after the jump so that a waiting interrupt is taken at once. */
	hot->target -= (uint32_t)cyc; cyc = -16; goto pop_pc;
#define POP(dst) do { \
	const uint8_t *p_ = hot->rd[sp >> 12]; \
	if (__builtin_expect(p_ != 0 && (sp & 0xFFF) != 0xFFF, 1)) { \
		p_ += sp; \
		(dst) = p_[0] | (uint32_t)p_[1] << 8; \
	} else { \
		hot->cyc = cyc; \
		(dst) = gb_emu_read(gb, (uint16_t)sp); \
		(dst) |= (uint32_t)gb_emu_read(gb, (uint16_t)(sp + 1)) << 8; \
	} \
	sp = (sp + 2) & 0xFFFF; \
} while (0)
op_c1: POP(bc); NEXT(12);
op_c5: PUSH_NEXT(bc, 16);
op_d1: POP(de); NEXT(12);
op_d5: PUSH_NEXT(de, 16);
op_e1: POP(hl); NEXT(12);
op_e5: PUSH_NEXT(hl, 16);
op_f1: POP(t);
	a = t >> 8;
	zero = !(t & 0x80);
	hot->sub = t & 0x40;
	hot->half = (t & 0x20) >> 1;
	carry = (t >> 4) & 1;
	NEXT(12);
op_f5: PUSH_NEXT(a << 8 | FLAGS(), 16);
op_c7: addr = 0x00; goto rst;
op_cf: addr = 0x08; goto rst;
op_d7: addr = 0x10; goto rst;
op_df: addr = 0x18; goto rst;
op_e7: addr = 0x20; goto rst;
op_ef: addr = 0x28; goto rst;
op_f7: addr = 0x30; goto rst;
op_ff: if (PC16() == 0x39) gb->rst38_loop++;
	addr = 0x38; goto rst;
rst:
	val = PC16();
	cyc -= 16;
	goto call;
op_e0: t = FETCH();
	if (t >= 0x80 && t != 0xFF) { gb->io[t] = (uint8_t)a; NEXT(12); }
	WRITE_NEXT(0xFF00 | t, a, 12);
op_f0: t = FETCH();
	if (t >= 0x80) { a = gb->io[t]; NEXT(12); }
	hot->cyc = cyc - 8; a = gb_slow_read(gb, 0xFF00 | t);
	if (t != 0x44) NEXT(12);
	/* Games wait for a screen line with LDH A,(LY); CP x; JR (N)Z back. Nothing changes
	 * until the next line, so skip the turns of the loop that are bound to repeat. */
	if (*pc == 0xFE) {
		if ((pc[2] | 8) != 0x28 || pc[3] != 0xFA) NEXT(12);
		if ((a == pc[1]) == (pc[2] == 0x28)) cyc -= gb_ly_wait(gb, 32);
		NEXT(12);
	}
	if ((*pc & 0xF8) != 0xB8 || (pc[1] | 8) != 0x28 || pc[2] != 0xFB) NEXT(12);
	switch (*pc & 7) {
	case 0: val = bc >> 8; break;
	case 1: val = bc & 0xFF; break;
	case 2: val = de >> 8; break;
	case 3: val = de & 0xFF; break;
	case 4: val = hl >> 8; break;
	case 5: val = hl & 0xFF; break;
	default: NEXT(12);
	}
	if ((a == val) == (pc[1] == 0x28)) cyc -= gb_ly_wait(gb, 28);
	NEXT(12);
op_e2: WRITE_NEXT(0xFF00 | (bc & 0xFF), a, 8);
op_f2: hot->cyc = cyc - 4; a = gb_slow_read(gb, 0xFF00 | (bc & 0xFF)); NEXT(8);
op_ea: IMM16(t); WRITE_NEXT(t, a, 16);
op_fa: IMM16(t); READ(a, t, 12); NEXT(16);
op_e8: val = (uint32_t)(int8_t)FETCH(); t = sp + val; addr = t & 0xFFFF; cyc -= 16; goto sp_flags;
op_f8: val = (uint32_t)(int8_t)FETCH(); t = sp + val; hl = t & 0xFFFF; addr = sp; cyc -= 12; goto sp_flags;
sp_flags:
	t ^= sp ^ val;
	hot->half = t;
	hot->sub = 0;
	carry = (t >> 8) & 1;
	zero = 1;
	sp = addr;
	goto next;
op_e9: JUMP_NEXT(hl, 4);
op_f9: sp = hl; NEXT(8);
op_f3: gb->ime = 0; NEXT(4);
op_fb: gb->ei_pending = 1; cyc -= 4; goto leave;
op_d3: goto undefined;
op_db: goto undefined;
op_dd: goto undefined;
op_e3: goto undefined;
op_e4: goto undefined;
op_eb: goto undefined;
op_ec: goto undefined;
op_ed: goto undefined;
op_f4: goto undefined;
op_fc: goto undefined;
op_fd: goto undefined;
undefined:
	pc--;
	gb->fault = 1;
	gb->fault_opcode = *pc;
	gb->fault_pc = (uint16_t)PC16();
	gb->fault_bank = gb->rom_bank;
	goto leave;

op_cb: val = FETCH();
	switch (val & 7) {
	case 0: t = (bc >> 8); break;
	case 1: t = (bc & 0xFF); break;
	case 2: t = (de >> 8); break;
	case 3: t = (de & 0xFF); break;
	case 4: t = (hl >> 8); break;
	case 5: t = (hl & 0xFF); break;
	case 6: READ(t, hl, 8); cyc -= (val & 0xC0) == 0x40 ? 4 : 8; break;
	default: t = a; break;
	}
	if (val >= 0x40) {
		uint32_t mask = 1u << ((val >> 3) & 7);
		if (val < 0x80) {
			zero = t & mask;
			hot->half = 0x10;
			hot->sub = 0;
			NEXT(8);
		}
		if (val < 0xC0) t &= ~mask;
		else t |= mask;
	} else {
		switch (val >> 3) {
		case 0: carry = t >> 7; t = ((t << 1) | carry) & 0xFF; break;            /* RLC */
		case 1: carry = t & 1; t = (t >> 1) | carry << 7; break;                 /* RRC */
		case 2: t = t << 1 | carry; carry = t >> 8; t &= 0xFF; break;            /* RL */
		case 3: t |= carry << 8; carry = t & 1; t >>= 1; break;                  /* RR */
		case 4: carry = t >> 7; t = (t << 1) & 0xFF; break;                      /* SLA */
		case 5: carry = t & 1; t = (t >> 1) | (t & 0x80); break;                 /* SRA */
		case 6: carry = 0; t = (t >> 4 | t << 4) & 0xFF; break;                  /* SWAP */
		default: carry = t & 1; t >>= 1; break;                                  /* SRL */
		}
		zero = t;
		hot->half = hot->sub = 0;
	}
	switch (val & 7) {
	case 0: bc = (bc & 0xFF) | (t) << 8; break;
	case 1: bc = (bc & 0xFF00) | (t); break;
	case 2: de = (de & 0xFF) | (t) << 8; break;
	case 3: de = (de & 0xFF00) | (t); break;
	case 4: hl = (hl & 0xFF) | (t) << 8; break;
	case 5: hl = (hl & 0xFF00) | (t); break;
	case 6: WRITE_NEXT(hl, t, 8);
	default: a = t; break;
	}
	NEXT(8);

leave:
	hot->cyc = cyc;
	gb->af = (uint16_t)(a << 8 | FLAGS());
	gb->bc = (uint16_t)bc;
	gb->de = (uint16_t)de;
	gb->hl = (uint16_t)hl;
	gb->sp = (uint16_t)sp;
	gb->pc = (uint16_t)PC16();
}

void gb_cpu_init(void) { gb_cpu_run(0); }
