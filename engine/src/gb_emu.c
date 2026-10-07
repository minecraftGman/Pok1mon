/* DMG Game Boy CPU, MBC3 mapper and LCD renderer.
 *
 * This is deliberately self contained: the PS1 frontend owns presentation and input,
 * while this file implements the cartridge-facing hardware required by Red and Blue.
 * Audio and link-cable emulation are not part of this first playable milestone.
 */
#include "gb_emu.h"

#include <string.h>

#define FZ 0x80
#define FN 0x40
#define FH 0x20
#define FC 0x10

/* reg[] layout: 0=C 1=B 2=E 3=D 4=L 5=H 6=F 7=A (see gb_emu.h). */
#define REG_A(g) ((g)->reg[7])
#define REG_F(g) ((uint8_t)((g)->reg[6] & 0xF0))
#define SET_A(g, v) ((g)->reg[7] = (uint8_t)(v))
#define SET_F(g, v) ((g)->reg[6] = (uint8_t)((v) & 0xF0))
#define REG_B(g) ((g)->reg[1])
#define REG_C(g) ((g)->reg[0])
#define SET_B(g, v) ((g)->reg[1] = (uint8_t)(v))
#define SET_C(g, v) ((g)->reg[0] = (uint8_t)(v))
#define REG_D(g) ((g)->reg[3])
#define REG_E(g) ((g)->reg[2])
#define SET_D(g, v) ((g)->reg[3] = (uint8_t)(v))
#define SET_E(g, v) ((g)->reg[2] = (uint8_t)(v))
#define REG_H(g) ((g)->reg[5])
#define REG_L(g) ((g)->reg[4])
#define SET_H(g, v) ((g)->reg[5] = (uint8_t)(v))
#define SET_L(g, v) ((g)->reg[4] = (uint8_t)(v))

/* Opcode register field (B,C,D,E,H,L,(HL),A) -> reg[] index; 6 is (HL), handled apart. */
static const uint8_t reg_index[8] = { 1, 0, 3, 2, 5, 4, 0xFF, 7 };

static uint8_t read8_slow(GbEmu *gb, uint16_t a);
static void flush_time(GbEmu *gb);

/* I/O registers whose value depends on elapsed time (reads) or that change when
 * timing is next evaluated (writes): 1 = catch up first, 2 = catch up first and
 * re-evaluate the next event after this instruction. */
static const uint8_t time_read_reg[128] = {
	[0x04] = 1, [0x05] = 1, [0x41] = 1, [0x44] = 1,
};
static const uint8_t time_write_reg[128] = {
	[0x04] = 1, [0x05] = 2, [0x06] = 2, [0x07] = 2,
	[0x40] = 2, [0x41] = 2, [0x44] = 2, [0x45] = 2,
};
static void write8_slow(GbEmu *gb, uint16_t a, uint8_t v);

/* Fast paths: one table lookup for ROM, VRAM, enabled cartridge RAM and WRAM. */
static inline uint8_t read8(GbEmu *gb, uint16_t a) {
	const uint8_t *p = gb->rpage[a >> 8];
	return p ? p[a & 0xFF] : read8_slow(gb, a);
}
static inline void write8(GbEmu *gb, uint16_t a, uint8_t v) {
	uint8_t *p = gb->wpage[a >> 8];
	if (p) {
		p += a & 0xFF;
		if (*p != v) {
			*p = v;
			gb->mem_changes++;
		}
	} else {
		write8_slow(gb, a, v);
	}
}

static void remap_rom(GbEmu *gb) {
	size_t base = (size_t)gb->rom_bank * 0x4000u;
	int i;
	for (i = 0; i < 0x40; i++) {
		size_t lo = (size_t)i * 0x100u, hi = base + lo;
		gb->rpage[i] = lo + 0x100u <= gb->rom_size ? gb->rom + lo : NULL;
		gb->rpage[0x40 + i] = hi + 0x100u <= gb->rom_size ? gb->rom + hi : NULL;
	}
}

static void remap_eram(GbEmu *gb) {
	int i;
	int on = gb->ram_enabled && gb->ram_bank <= 3;
	for (i = 0; i < 0x20; i++) {
		uint8_t *p = on ? &gb->eram[(size_t)gb->ram_bank * 0x2000u + (size_t)i * 0x100u] : NULL;
		gb->rpage[0xA0 + i] = p;
		gb->wpage[0xA0 + i] = p;
	}
}

static void remap_all(GbEmu *gb) {
	int i;
	remap_rom(gb);
	remap_eram(gb);
	for (i = 0; i < 0x20; i++) {
		gb->rpage[0x80 + i] = &gb->vram[i * 0x100]; /* VRAM reads; writes stay on the dirty-tracked path */
		gb->rpage[0xC0 + i] = &gb->wram[i * 0x100];
		gb->wpage[0xC0 + i] = &gb->wram[i * 0x100];
	}
	for (i = 0; i < 0x1E; i++) { /* echo RAM $E000-$FDFF */
		gb->rpage[0xE0 + i] = &gb->wram[i * 0x100];
		gb->wpage[0xE0 + i] = &gb->wram[i * 0x100];
	}
}

static void write16(GbEmu *gb, uint16_t a, uint16_t v) {
	write8(gb, a, (uint8_t)v);
	write8(gb, (uint16_t)(a + 1), (uint8_t)(v >> 8));
}

static uint8_t joyp(GbEmu *gb) {
	uint8_t out = (uint8_t)(0xCF | (gb->io[0] & 0x30));
	if (!(gb->io[0] & 0x10))
		out &= (uint8_t)~(gb->buttons & 0x0F);
	if (!(gb->io[0] & 0x20))
		out &= (uint8_t)~((gb->buttons >> 4) & 0x0F);
	return out;
}

static uint8_t read8_slow(GbEmu *gb, uint16_t a) {
	if (a >= 0xFF00) { /* I/O, HRAM, IE: by far the most common non-paged accesses */
		uint8_t r;
		if (a >= 0xFF80)
			return a < 0xFFFF ? gb->hram[a - 0xFF80] : gb->io[0x7F];
		r = (uint8_t)(a - 0xFF00);
		if (r == 0x00) return joyp(gb);
		if (time_read_reg[r]) {
			gb->time_reads++;
			flush_time(gb);
		}
		if (r == 0x04) return (uint8_t)(gb->div_counter >> 8);
		if (r == 0x41) return (uint8_t)(gb->io[r] | 0x80);
		return gb->io[r];
	}
	if (a < 0x4000)
		return a < gb->rom_size ? gb->rom[a] : 0xFF;
	if (a < 0x8000) {
		size_t off = (size_t)gb->rom_bank * 0x4000u + (a - 0x4000u);
		return off < gb->rom_size ? gb->rom[off] : 0xFF;
	}
	if (a < 0xA000)
		return gb->vram[a - 0x8000];
	if (a < 0xC000) {
		if (!gb->ram_enabled || gb->ram_bank > 3)
			return 0xFF;
		return gb->eram[(size_t)gb->ram_bank * 0x2000u + (a - 0xA000u)];
	}
	if (a < 0xE000)
		return gb->wram[a - 0xC000];
	if (a < 0xFE00)
		return gb->wram[a - 0xE000];
	if (a < 0xFEA0)
		return gb->oam[a - 0xFE00];
	if (a < 0xFF00)
		return 0xFF;
	if (a < 0xFF80) {
		uint8_t r = (uint8_t)(a - 0xFF00);
		if (r == 0x00) return joyp(gb);
		if (r == 0x04) return (uint8_t)(gb->div_counter >> 8);
		if (r == 0x41) return (uint8_t)(gb->io[r] | 0x80);
		if (r == 0x44) return gb->io[r];
		return gb->io[r];
	}
	if (a < 0xFFFF)
		return gb->hram[a - 0xFF80];
	return gb->io[0x7F];
}

static void write8_slow(GbEmu *gb, uint16_t a, uint8_t v) {
	if (a >= 0xFF80 && a < 0xFFFF) {
		if (gb->hram[a - 0xFF80] != v) {
			gb->hram[a - 0xFF80] = v;
			gb->mem_changes++;
		}
		return;
	}
	if (a < 0x8000)
		gb->mem_changes++; /* MBC register write: always treated as a state change */
	if (a >= 0xFF00 && a < 0xFF80)
		goto io_write;
	if (a < 0x2000) {
		gb->ram_enabled = (uint8_t)((v & 0x0F) == 0x0A);
		remap_eram(gb);
		return;
	}
	if (a < 0x4000) {
		gb->rom_bank = (uint8_t)(v & 0x7F);
		if (!gb->rom_bank) gb->rom_bank = 1;
		remap_rom(gb);
		return;
	}
	if (a < 0x6000) {
		/* 0-3 select cartridge RAM.  08-0C are MBC3 RTC registers; Red/Blue
		 * can run without wall-clock support, so they read as an unavailable bank. */
		gb->ram_bank = v;
		remap_eram(gb);
		return;
	}
	if (a < 0x8000)
		return; /* MBC3 RTC latch: no-op in this non-persistent runtime. */
	if (a < 0xA000) {
		if (gb->vram[a - 0x8000] != v) {
			unsigned off = a - 0x8000u;
			gb->vram[off] = v;
			gb->video_dirty = 1;
			gb->mem_changes++;
			if (off < 0x1800) { /* tile data */
				gb->bg_tile_dirty[off >> 4] = 1;
				gb->bg_any_tile_dirty = 1;
			} else if (((off >= 0x1C00) ? 1 : 0) == gb->bg_cached_map) { /* cached tile map */
				gb->bg_cell_dirty[off & 0x3FF] = 1;
			}
		}
		return;
	}
	if (a < 0xC000) {
		if (gb->ram_enabled && gb->ram_bank < 4) {
			gb->eram[(size_t)gb->ram_bank * 0x2000u + (a - 0xA000u)] = v;
			gb->mem_changes++;
		}
		return;
	}
	if (a < 0xE000) {
		gb->wram[a - 0xC000] = v;
		return;
	}
	if (a < 0xFE00) {
		gb->wram[a - 0xE000] = v;
		return;
	}
	if (a < 0xFEA0) {
		if (gb->oam[a - 0xFE00] != v) {
			gb->oam[a - 0xFE00] = v;
			gb->video_dirty = 1;
			gb->mem_changes++;
		}
		return;
	}
	if (a < 0xFF00)
		return;
io_write:
	if (a < 0xFF80) {
		uint8_t r = (uint8_t)(a - 0xFF00);
		if (r != 0x00)
			gb->mem_changes++; /* conservative: any I/O write counts as a state change, except
			                    * the joypad select lines, which loop_check compares as state */
		if (time_write_reg[r]) {
			gb->time_reads++;
			flush_time(gb);
			if (time_write_reg[r] == 2) gb->next_event = 0; /* re-evaluate after this instruction */
		}
		if (r == 0x00) {
			gb->io[0] = (uint8_t)((gb->io[0] & 0xCF) | (v & 0x30));
		} else if (r == 0x04) {
			gb->div_counter = 0;
		} else if (r == 0x44) {
			gb->io[r] = 0;
			gb->ppu_counter = 0;
			gb->ppu_dirty = 1;
		} else if (r == 0x46) {
			uint16_t src = (uint16_t)v << 8;
			int i;
			gb->io[r] = v;
			for (i = 0; i < 0xA0; i++) {
				uint8_t b = read8(gb, (uint16_t)(src + i));
				if (gb->oam[i] != b) {
					gb->oam[i] = b;
					gb->video_dirty = 1;
				}
			}
		} else if (r == 0x41) {
			gb->io[r] = (uint8_t)((gb->io[r] & 0x07) | (v & 0x78));
			gb->ppu_dirty = 1;
		} else {
			/* LCDC, scroll, palettes and window position feed render(); LCDC and
			 * LYC also feed the STAT line. Compare so rewrites of the same value
			 * (which the game does every frame) don't force a re-render. */
			if (r >= 0x40 && r <= 0x4B && gb->io[r] != v) {
				gb->video_dirty = 1;
				if (r == 0x40 || r == 0x45) gb->ppu_dirty = 1;
			}
			gb->io[r] = v;
		}
		return;
	}
	if (a < 0xFFFF) {
		gb->hram[a - 0xFF80] = v;
		gb->mem_changes++;
		return;
	}
	gb->io[0x7F] = v;
	gb->mem_changes++;
}

static uint8_t fetch8(GbEmu *gb) { return read8(gb, gb->pc++); }
static uint16_t fetch16(GbEmu *gb) {
	uint8_t lo = fetch8(gb);
	return (uint16_t)(lo | ((uint16_t)fetch8(gb) << 8));
}
static void push16(GbEmu *gb, uint16_t v) {
	write8(gb, --gb->sp, (uint8_t)(v >> 8));
	write8(gb, --gb->sp, (uint8_t)v);
}
static uint16_t pop16(GbEmu *gb) {
	uint8_t lo = read8(gb, gb->sp++);
	return (uint16_t)(lo | ((uint16_t)read8(gb, gb->sp++) << 8));
}

static inline uint8_t get_r(GbEmu *gb, int r) {
	return r == 6 ? read8(gb, gb->hl) : gb->reg[reg_index[r]];
}
static inline void set_r(GbEmu *gb, int r, uint8_t v) {
	if (r == 6) write8(gb, gb->hl, v);
	else gb->reg[reg_index[r]] = v;
}

static uint8_t inc8(GbEmu *gb, uint8_t a) {
	uint8_t v = (uint8_t)(a + 1);
	uint8_t f = (uint8_t)(REG_F(gb) & FC);
	if (!v) f |= FZ;
	if ((a & 0x0F) == 0x0F) f |= FH;
	SET_F(gb, f);
	return v;
}
static uint8_t dec8(GbEmu *gb, uint8_t a) {
	uint8_t v = (uint8_t)(a - 1);
	uint8_t f = (uint8_t)((REG_F(gb) & FC) | FN);
	if (!v) f |= FZ;
	if ((a & 0x0F) == 0) f |= FH;
	SET_F(gb, f);
	return v;
}
static void add_a(GbEmu *gb, uint8_t v, uint8_t carry) {
	uint8_t a = REG_A(gb);
	uint16_t n = (uint16_t)a + v + carry;
	uint8_t f = 0;
	if (!(uint8_t)n) f |= FZ;
	if (((a & 15) + (v & 15) + carry) > 15) f |= FH;
	if (n > 255) f |= FC;
	SET_A(gb, (uint8_t)n); SET_F(gb, f);
}
static void sub_a(GbEmu *gb, uint8_t v, uint8_t carry, int store) {
	uint8_t a = REG_A(gb);
	uint16_t sub = (uint16_t)v + carry;
	uint8_t out = (uint8_t)(a - sub);
	uint8_t f = FN;
	if (!out) f |= FZ;
	if ((a & 15) < ((v & 15) + carry)) f |= FH;
	if (a < sub) f |= FC;
	if (store) SET_A(gb, out);
	SET_F(gb, f);
}
static void and_a(GbEmu *gb, uint8_t v) { uint8_t a = (uint8_t)(REG_A(gb) & v); SET_A(gb, a); SET_F(gb, (uint8_t)(a ? FH : FZ | FH)); }
static void xor_a(GbEmu *gb, uint8_t v) { uint8_t a = (uint8_t)(REG_A(gb) ^ v); SET_A(gb, a); SET_F(gb, a ? 0 : FZ); }
static void or_a(GbEmu *gb, uint8_t v) { uint8_t a = (uint8_t)(REG_A(gb) | v); SET_A(gb, a); SET_F(gb, a ? 0 : FZ); }
static void add_hl(GbEmu *gb, uint16_t v) {
	uint32_t n = (uint32_t)gb->hl + v;
	uint8_t f = (uint8_t)(REG_F(gb) & FZ);
	if (((gb->hl & 0x0FFF) + (v & 0x0FFF)) > 0x0FFF) f |= FH;
	if (n > 0xFFFF) f |= FC;
	gb->hl = (uint16_t)n; SET_F(gb, f);
}
static void add_sp_signed(GbEmu *gb, int8_t d, int set_hl) {
	uint16_t sp = gb->sp;
	uint16_t n = (uint16_t)(sp + d);
	uint8_t u = (uint8_t)d;
	uint8_t f = 0;
	if (((sp & 0x0F) + (u & 0x0F)) > 0x0F) f |= FH;
	if (((sp & 0xFF) + u) > 0xFF) f |= FC;
	if (set_hl) gb->hl = n; else gb->sp = n;
	SET_F(gb, f);
}

static int cond(GbEmu *gb, int n) {
	uint8_t f = REG_F(gb);
	switch (n) { case 0: return !(f & FZ); case 1: return f & FZ; case 2: return !(f & FC); default: return f & FC; }
}

static int cb_step(GbEmu *gb) {
	uint8_t op = fetch8(gb), v = get_r(gb, op & 7), f = 0;
	int r = op & 7, group = op >> 6, bit = (op >> 3) & 7;
	if (group == 0) {
		switch ((op >> 3) & 7) {
		case 0: f = (uint8_t)(v >> 7); v = (uint8_t)((v << 1) | f); break; /* RLC */
		case 1: f = (uint8_t)(v & 1); v = (uint8_t)((v >> 1) | (f << 7)); break; /* RRC */
		case 2: { uint8_t c = (uint8_t)((REG_F(gb) & FC) != 0); f = (uint8_t)(v >> 7); v = (uint8_t)((v << 1) | c); break; }
		case 3: { uint8_t c = (uint8_t)((REG_F(gb) & FC) != 0); f = (uint8_t)(v & 1); v = (uint8_t)((v >> 1) | (c << 7)); break; }
		case 4: f = (uint8_t)(v >> 7); v <<= 1; break; /* SLA */
		case 5: f = (uint8_t)(v & 1); v = (uint8_t)((v >> 1) | (v & 0x80)); break; /* SRA */
		case 6: v = (uint8_t)((v << 4) | (v >> 4)); break; /* SWAP */
		default: f = (uint8_t)(v & 1); v >>= 1; break; /* SRL */
		}
		if (!v) f |= FZ;
		if (f & 1) f = (uint8_t)((f & FZ) | FC);
		else f &= FZ;
		SET_F(gb, f); set_r(gb, r, v);
		return r == 6 ? 16 : 8;
	}
	if (group == 1) {
		f = (uint8_t)((REG_F(gb) & FC) | FH);
		if (!(v & (1u << bit))) f |= FZ;
		SET_F(gb, f); return r == 6 ? 12 : 8;
	}
	if (group == 2) v &= (uint8_t)~(1u << bit); else v |= (uint8_t)(1u << bit);
	set_r(gb, r, v); return r == 6 ? 16 : 8;
}

/* Called whenever a backward JR/JP is taken (so gb->pc is the loop head).  If this
 * is a repeat visit to that loop head and, since the previous visit, the registers
 * are identical, no byte of machine state was modified, no time-dependent register
 * was read, and no interrupt or HALT occurred, then one iteration is a pure function
 * of unchanging state: it repeats identically until a hardware event (VBlank, timer
 * overflow, STAT) changes something.  idle_period tells run_frame how many cycles one
 * iteration takes so whole iterations can be skipped. */
static inline void loop_check(GbEmu *gb) {
	struct GbLoopCp *cp = &gb->loop_cp[(gb->pc ^ (gb->pc >> 2)) & 3];
	uint8_t ime = (uint8_t)(gb->ime | (gb->ime_delay << 1));
	if (cp->valid && cp->pc == gb->pc && cp->changes == gb->mem_changes &&
	    cp->af == gb->af && cp->bc == gb->bc && cp->de == gb->de && cp->hl == gb->hl &&
	    cp->sp == gb->sp && cp->ime == ime && cp->iflag == gb->io[0x0F] && cp->joyp == gb->io[0x00] && cp->treads == gb->time_reads &&
	    cp->ints == gb->int_count && cp->halts == gb->halt_count) {
		gb->idle_period = (int32_t)(gb->cyc_step - cp->cyc);
		gb->idle_if = gb->io[0x0F];
	} else {
		cp->valid = 1; cp->pc = gb->pc; cp->af = gb->af; cp->bc = gb->bc;
		cp->de = gb->de; cp->hl = gb->hl; cp->sp = gb->sp; cp->ime = ime; cp->iflag = gb->io[0x0F]; cp->joyp = gb->io[0x00];
		cp->changes = gb->mem_changes; cp->treads = gb->time_reads;
		cp->ints = gb->int_count; cp->halts = gb->halt_count;
	}
	cp->cyc = gb->cyc_step;
}

static int step(GbEmu *gb, uint8_t pending) {
	uint8_t op, v;
	uint16_t nn, op_pc;
	int r, cycles = 4;

	if (pending || gb->ime_delay) { /* the overwhelmingly common case skips all of this */
		if (gb->ime_delay) {
			if (!--gb->ime_delay) gb->ime = 1;
		}
		if (pending) gb->halted = 0;
		if (gb->ime && pending) {
			int n;
			for (n = 0; n < 5; n++) if (pending & (1u << n)) break;
			gb->ime = 0; gb->io[0x0F] &= (uint8_t)~(1u << n);
			gb->int_count++;
			push16(gb, gb->pc); gb->pc = (uint16_t)(0x40 + n * 8);
			return 20;
		}
	}
	if (gb->halted) return 4;

	op_pc = gb->pc;
	/* Preserve the instruction which first arrived at the $38 restart vector.
	 * The vector itself may be $FF and recurse, so recording RST provenance
	 * alone cannot distinguish an explicit RST from a bad jump or return. */
	if (op_pc == 0x0038 && !gb->vector38_entry_seen) {
		gb->vector38_entry_seen = 1;
		gb->vector38_entry_prev_pc = gb->last_pc;
		gb->vector38_entry_prev_opcode = gb->last_opcode;
	}
	op = fetch8(gb);
	if (gb->trace_enabled && !gb->trace_frozen) {
		GbTrace *t = &gb->trace[gb->trace_next];
		t->pc = op_pc; t->opcode = op; t->bank = gb->rom_bank;
		t->sp = gb->sp; t->af = gb->af; t->bc = gb->bc;
		t->de = gb->de; t->hl = gb->hl;
		t->stack_word = read8(gb, gb->sp);
		t->stack_word |= (uint16_t)read8(gb, (uint16_t)(gb->sp + 1)) << 8;
		gb->trace_next = (uint8_t)((gb->trace_next + 1) % GB_TRACE_LEN);
		if (gb->trace_count < GB_TRACE_LEN) gb->trace_count++;
		if (op == 0xFF) gb->trace_frozen = 1;
	}
	/* Preserve the instruction that most recently changed/advanced PC.  This
	 * makes a legal but unexpected trip through a restart vector diagnosable
	 * on hardware without changing emulation behaviour. */
	gb->last_pc = op_pc;
	gb->last_opcode = op;
	if ((op & 0xC0) == 0x40) {
		if (op == 0x76) { gb->halted = 1; return 4; }
		set_r(gb, (op >> 3) & 7, get_r(gb, op & 7));
		return (((op >> 3) & 7) == 6 || (op & 7) == 6) ? 8 : 4;
	}
	if ((op & 0xC0) == 0x80) {
		v = get_r(gb, op & 7);
		switch ((op >> 3) & 7) {
		case 0: add_a(gb, v, 0); break; case 1: add_a(gb, v, (uint8_t)((REG_F(gb) & FC) != 0)); break;
		case 2: sub_a(gb, v, 0, 1); break; case 3: sub_a(gb, v, (uint8_t)((REG_F(gb) & FC) != 0), 1); break;
		case 4: and_a(gb, v); break; case 5: xor_a(gb, v); break; case 6: or_a(gb, v); break; default: sub_a(gb, v, 0, 0); break;
		}
		return (op & 7) == 6 ? 8 : 4;
	}
	if (op < 0x40) { /* every pattern below needs bits 7:6 clear */
	if ((op & 0xC7) == 0x04) { r = (op >> 3) & 7; set_r(gb, r, inc8(gb, get_r(gb, r))); return r == 6 ? 12 : 4; }
	if ((op & 0xC7) == 0x05) { r = (op >> 3) & 7; set_r(gb, r, dec8(gb, get_r(gb, r))); return r == 6 ? 12 : 4; }
	if ((op & 0xC7) == 0x06) { r = (op >> 3) & 7; set_r(gb, r, fetch8(gb)); return r == 6 ? 12 : 8; }
	if ((op & 0xCF) == 0x01) { nn = fetch16(gb); switch ((op >> 4) & 3) { case 0: gb->bc=nn; break; case 1: gb->de=nn; break; case 2: gb->hl=nn; break; default: gb->sp=nn; break; } return 12; }
	if ((op & 0xCF) == 0x03) { switch ((op >> 4) & 3) { case 0: gb->bc++; break; case 1: gb->de++; break; case 2: gb->hl++; break; default: gb->sp++; break; } return 8; }
	if ((op & 0xCF) == 0x0B) { switch ((op >> 4) & 3) { case 0: gb->bc--; break; case 1: gb->de--; break; case 2: gb->hl--; break; default: gb->sp--; break; } return 8; }
	if ((op & 0xCF) == 0x09) { switch ((op >> 4) & 3) { case 0: nn=gb->bc; break; case 1: nn=gb->de; break; case 2: nn=gb->hl; break; default: nn=gb->sp; break; } add_hl(gb, nn); return 8; }
		}

	switch (op) {
	case 0x00: break;
	case 0x02: write8(gb, gb->bc, REG_A(gb)); cycles=8; break;
	case 0x0A: SET_A(gb, read8(gb, gb->bc)); cycles=8; break;
	case 0x07: v=REG_A(gb); SET_A(gb,(uint8_t)((v<<1)|(v>>7))); SET_F(gb,(v&0x80)?FC:0); break;
	case 0x08: nn=fetch16(gb); write16(gb,nn,gb->sp); cycles=20; break;
	case 0x0F: v=REG_A(gb); SET_A(gb,(uint8_t)((v>>1)|(v<<7))); SET_F(gb,(v&1)?FC:0); break;
	case 0x10: fetch8(gb); gb->halted=1; cycles=4; break;
	case 0x12: write8(gb,gb->de,REG_A(gb)); cycles=8; break;
	case 0x1A: SET_A(gb,read8(gb,gb->de)); cycles=8; break;
	case 0x17: v=REG_A(gb); { uint8_t c=(uint8_t)((REG_F(gb)&FC)!=0); SET_A(gb,(uint8_t)((v<<1)|c)); SET_F(gb,(v&0x80)?FC:0); } break;
	case 0x18:
		/* JR is relative to PC AFTER fetching the displacement. Keep the fetch
		 * separate so operand evaluation order cannot select the old PC. */
		v = fetch8(gb);
		gb->pc = (uint16_t)(gb->pc + (int8_t)v);
		if ((int8_t)v < 0) loop_check(gb);
		cycles = 12;
		break;
	case 0x1F: v=REG_A(gb); { uint8_t c=(uint8_t)((REG_F(gb)&FC)!=0); SET_A(gb,(uint8_t)((v>>1)|(c<<7))); SET_F(gb,(v&1)?FC:0); } break;
	case 0x20: v=fetch8(gb); if (cond(gb,0)) {gb->pc=(uint16_t)(gb->pc+(int8_t)v);if((int8_t)v<0)loop_check(gb);cycles=12;} else cycles=8; break;
	case 0x22: write8(gb,gb->hl++,REG_A(gb)); cycles=8; break;
	case 0x27: { uint8_t a=REG_A(gb), f=REG_F(gb), adj=0, c=f&FC; if (!(f&FN)) { if ((f&FH)||(a&15)>9) adj|=6; if (c||a>0x99) {adj|=0x60;c=FC;} a=(uint8_t)(a+adj); } else { if(f&FH)adj|=6; if(c)adj|=0x60; a=(uint8_t)(a-adj); } f=(uint8_t)((f&FN)|c); if(!a)f|=FZ; SET_A(gb,a);SET_F(gb,f); } break;
	case 0x28: v=fetch8(gb); if (cond(gb,1)) {gb->pc=(uint16_t)(gb->pc+(int8_t)v);if((int8_t)v<0)loop_check(gb);cycles=12;} else cycles=8; break;
	case 0x2A: SET_A(gb,read8(gb,gb->hl++)); cycles=8; break;
	case 0x2F: SET_A(gb,(uint8_t)~REG_A(gb)); SET_F(gb,(uint8_t)(REG_F(gb)|FN|FH)); break;
	case 0x30: v=fetch8(gb); if (cond(gb,2)) {gb->pc=(uint16_t)(gb->pc+(int8_t)v);if((int8_t)v<0)loop_check(gb);cycles=12;} else cycles=8; break;
	case 0x32: write8(gb,gb->hl--,REG_A(gb)); cycles=8; break;
	case 0x37: SET_F(gb,(uint8_t)((REG_F(gb)&FZ)|FC)); break;
	case 0x38: v=fetch8(gb); if (cond(gb,3)) {gb->pc=(uint16_t)(gb->pc+(int8_t)v);if((int8_t)v<0)loop_check(gb);cycles=12;} else cycles=8; break;
	case 0x3A: SET_A(gb,read8(gb,gb->hl--)); cycles=8; break;
	case 0x3F: SET_F(gb,(uint8_t)((REG_F(gb)&FZ)|((REG_F(gb)&FC)?0:FC))); break;
	case 0xC0: if(cond(gb,0)){gb->pc=pop16(gb);cycles=20;} else cycles=8; break;
	case 0xC1: gb->bc=pop16(gb); cycles=12; break;
	case 0xC2: nn=fetch16(gb); if(cond(gb,0)){gb->pc=nn;if(nn<=op_pc)loop_check(gb);cycles=16;} else cycles=12; break;
	case 0xC3: gb->pc=fetch16(gb); if (gb->pc <= op_pc) loop_check(gb); cycles=16; break;
	case 0xC4: nn=fetch16(gb); if(cond(gb,0)){push16(gb,gb->pc);gb->pc=nn;cycles=24;} else cycles=12; break;
	case 0xC5: push16(gb,gb->bc); cycles=16; break;
	case 0xC6: add_a(gb,fetch8(gb),0); cycles=8; break;
	case 0xC7: push16(gb,gb->pc);gb->pc=0x00;cycles=16;break;
	case 0xC8: if(cond(gb,1)){gb->pc=pop16(gb);cycles=20;} else cycles=8; break;
	case 0xC9: gb->pc=pop16(gb);cycles=16;break;
	case 0xCA: nn=fetch16(gb);if(cond(gb,1)){gb->pc=nn;if(nn<=op_pc)loop_check(gb);cycles=16;}else cycles=12;break;
	case 0xCB: return cb_step(gb);
	case 0xCC: nn=fetch16(gb);if(cond(gb,1)){push16(gb,gb->pc);gb->pc=nn;cycles=24;}else cycles=12;break;
	case 0xCD: nn=fetch16(gb);push16(gb,gb->pc);gb->pc=nn;cycles=24;break;
	case 0xCE: add_a(gb,fetch8(gb),(uint8_t)((REG_F(gb)&FC)!=0));cycles=8;break;
	case 0xCF: push16(gb,gb->pc);gb->pc=0x08;cycles=16;break;
	case 0xD0: if(cond(gb,2)){gb->pc=pop16(gb);cycles=20;}else cycles=8;break;
	case 0xD1: gb->de=pop16(gb);cycles=12;break;
	case 0xD2: nn=fetch16(gb);if(cond(gb,2)){gb->pc=nn;if(nn<=op_pc)loop_check(gb);cycles=16;}else cycles=12;break;
	case 0xD4: nn=fetch16(gb);if(cond(gb,2)){push16(gb,gb->pc);gb->pc=nn;cycles=24;}else cycles=12;break;
	case 0xD5: push16(gb,gb->de);cycles=16;break;
	case 0xD6: sub_a(gb,fetch8(gb),0,1);cycles=8;break;
	case 0xD7: push16(gb,gb->pc);gb->pc=0x10;cycles=16;break;
	case 0xD8: if(cond(gb,3)){gb->pc=pop16(gb);cycles=20;}else cycles=8;break;
	case 0xD9: gb->pc=pop16(gb);gb->ime=1;gb->ime_delay=0;cycles=16;break;
	case 0xDA: nn=fetch16(gb);if(cond(gb,3)){gb->pc=nn;if(nn<=op_pc)loop_check(gb);cycles=16;}else cycles=12;break;
	case 0xDC: nn=fetch16(gb);if(cond(gb,3)){push16(gb,gb->pc);gb->pc=nn;cycles=24;}else cycles=12;break;
	case 0xDE: sub_a(gb,fetch8(gb),(uint8_t)((REG_F(gb)&FC)!=0),1);cycles=8;break;
	case 0xDF: push16(gb,gb->pc);gb->pc=0x18;cycles=16;break;
	case 0xE0: write8(gb,(uint16_t)(0xFF00+fetch8(gb)),REG_A(gb));cycles=12;break;
	case 0xE1: gb->hl=pop16(gb);cycles=12;break;
	case 0xE2: write8(gb,(uint16_t)(0xFF00+REG_C(gb)),REG_A(gb));cycles=8;break;
	case 0xE5: push16(gb,gb->hl);cycles=16;break;
	case 0xE6: and_a(gb,fetch8(gb));cycles=8;break;
	case 0xE7: push16(gb,gb->pc);gb->pc=0x20;cycles=16;break;
	case 0xE8: add_sp_signed(gb,(int8_t)fetch8(gb),0);cycles=16;break;
	case 0xE9: gb->pc=gb->hl;cycles=4;break;
	case 0xEA: nn=fetch16(gb);write8(gb,nn,REG_A(gb));cycles=16;break;
	case 0xEE: xor_a(gb,fetch8(gb));cycles=8;break;
	case 0xEF: push16(gb,gb->pc);gb->pc=0x28;cycles=16;break;
	case 0xF0: SET_A(gb,read8(gb,(uint16_t)(0xFF00+fetch8(gb))));cycles=12;break;
	case 0xF1: gb->af=(uint16_t)(pop16(gb)&0xFFF0);cycles=12;break;
	case 0xF2: SET_A(gb,read8(gb,(uint16_t)(0xFF00+REG_C(gb))));cycles=8;break;
	case 0xF3: gb->ime=0;gb->ime_delay=0;break;
	case 0xF5: push16(gb,gb->af);cycles=16;break;
	case 0xF6: or_a(gb,fetch8(gb));cycles=8;break;
	case 0xF7: push16(gb,gb->pc);gb->pc=0x30;cycles=16;break;
	case 0xF8: add_sp_signed(gb,(int8_t)fetch8(gb),1);cycles=12;break;
	case 0xF9: gb->sp=gb->hl;cycles=8;break;
	case 0xFA: nn=fetch16(gb);SET_A(gb,read8(gb,nn));cycles=16;break;
	case 0xFB: gb->ime_delay=2;break;
	case 0xFE: sub_a(gb,fetch8(gb),0,0);cycles=8;break;
	case 0xFF:
			/* Keep the original source even if $0038 itself contains $FF and
			 * repeatedly overwrites the latest-event trace. */
			if (!gb->rst38_first_seen) {
				gb->rst38_first_seen = 1;
				gb->rst38_first_source_pc = op_pc;
				gb->rst38_first_return_pc = gb->pc;
			}
		/* RST $38 is an official LR35902 instruction.  Record its origin before
		 * executing it so a startup loop at the vector can be traced on the PS1. */
		gb->rst38_source_pc = op_pc;
		gb->rst38_return_pc = gb->pc;
		gb->rst38_count++;
		push16(gb, gb->pc);
		gb->pc = 0x38;
		cycles = 16;
		break;
	default:
		/* Official Pokémon ROM code never uses an undocumented LR35902 opcode.
		 * Record one as a hard fault rather than silently treating it as a NOP:
		 * the latter conceals a bad jump or a missing CPU implementation and
		 * turns the result into an opaque white screen. */
		gb->fault = 1;
		gb->fault_opcode = op;
		gb->fault_pc = op_pc;
		break;
	}
	return cycles;
}

static uint16_t shade(uint8_t p, uint8_t color) {
	static const uint16_t mono[4] = { 0x7FFF, 0x56B5, 0x2D6B, 0x0000 };
	return mono[(p >> (color * 2)) & 3];
}

static void make_palette(uint16_t out[4], uint8_t p) {
	int i;
	for (i = 0; i < 4; i++) out[i] = shade(p, (uint8_t)i);
}

/* Render a contiguous part of one tile-map row.  This fetches each tile row once,
 * rather than decoding its tile and row independently for every screen pixel. */
static void render_bg_span(GbEmu *gb, uint16_t *pixels, uint8_t *colors,
	int start, int end, int sx, int sy, int map, int base, const uint16_t palette[4]) {
	while (start < end) {
		int tile_x, bit, count, addr, i;
		uint8_t tile, lo, hi;
		sx &= 255;
		tile_x = sx >> 3;
		bit = sx & 7;
		count = 8 - bit;
		tile = gb->vram[map + (sy >> 3) * 32 + tile_x];
		if (count > end - start) count = end - start;
		addr = base ? tile * 16 : (int)(int8_t)tile * 16 + 0x1000;
		lo = gb->vram[addr + (sy & 7) * 2];
		hi = gb->vram[addr + (sy & 7) * 2 + 1];
		for (i = 0; i < count; i++, bit++) {
			uint8_t color = (uint8_t)(((hi >> (7 - bit)) & 1) << 1 |
				((lo >> (7 - bit)) & 1));
			colors[start + i] = color;
			pixels[start + i] = palette[color];
		}
		start += count;
		sx += count;
	}
}

typedef uint32_t __attribute__((may_alias)) u32_alias;

/* Copy n 16-bit pixels, a word at a time when both pointers allow it. */
static inline void copy16(uint16_t *d, const uint16_t *s, int n) {
	if ((((uintptr_t)d | (uintptr_t)s) & 3u) == 0) {
		u32_alias *dw = (u32_alias *)d;
		const u32_alias *sw = (const u32_alias *)s;
		int w = n >> 1;
		while (w >= 4) {
			dw[0] = sw[0]; dw[1] = sw[1]; dw[2] = sw[2]; dw[3] = sw[3];
			dw += 4; sw += 4; w -= 4;
		}
		while (w-- > 0) *dw++ = *sw++;
		if (n & 1) d[n - 1] = s[n - 1];
	} else {
		while (n-- > 0) *d++ = *s++;
	}
}

/* Copy `count` pixels of a cached 256-wide BG row starting at column sx (wrapping). */
static inline void copy_bg_line(uint16_t *dst, const uint16_t *row, int sx, int count) {
	int first;
	sx &= 255;
	first = 256 - sx;
	if (first > count) first = count;
	copy16(dst, row + sx, first);
	if (first < count) copy16(dst + first, row, count - first);
}

/* Bring bg_cache up to date for the BG map/tile-base/palette currently selected. */
static void bg_cache_refresh(GbEmu *gb, int map, int base, const uint16_t palette[4]) {
	uint8_t msel = (uint8_t)(map != 0x1800), bsel = (uint8_t)(base != 0), bgp = gb->io[0x47];
	int i;
	if (gb->bg_all_dirty || msel != gb->bg_cached_map || bsel != gb->bg_cached_base ||
	    bgp != gb->bg_cached_bgp) {
		memset(gb->bg_cell_dirty, 1, sizeof(gb->bg_cell_dirty));
		memset(gb->bg_tile_dirty, 0, sizeof(gb->bg_tile_dirty));
		gb->bg_any_tile_dirty = 0;
		gb->bg_all_dirty = 0;
		gb->bg_cached_map = msel; gb->bg_cached_base = bsel; gb->bg_cached_bgp = bgp;
	} else if (gb->bg_any_tile_dirty) {
		/* Tile graphics changed (e.g. animated water): redraw the cells that use them. */
		for (i = 0; i < 1024; i++) {
			uint8_t tile = gb->vram[map + i];
			int idx = bsel ? tile : 256 + (int)(int8_t)tile;
			if (gb->bg_tile_dirty[idx]) gb->bg_cell_dirty[i] = 1;
		}
		memset(gb->bg_tile_dirty, 0, sizeof(gb->bg_tile_dirty));
		gb->bg_any_tile_dirty = 0;
	}
	for (i = 0; i < 1024; i++) {
		uint8_t tile;
		int addr, row, b;
		uint16_t *dst;
		if (!gb->bg_cell_dirty[i]) continue;
		gb->bg_cell_dirty[i] = 0;
		tile = gb->vram[map + i];
		addr = bsel ? tile * 16 : (int)(int8_t)tile * 16 + 0x1000;
		dst = &gb->bg_cache[(i >> 5) * 8 * 256 + (i & 31) * 8];
		for (row = 0; row < 8; row++, dst += 256) {
			uint8_t lo = gb->vram[addr + row * 2], hi = gb->vram[addr + row * 2 + 1];
			for (b = 0; b < 8; b++)
				dst[b] = palette[(((hi >> (7 - b)) & 1) << 1) | ((lo >> (7 - b)) & 1)];
		}
	}
}

static void render_frame(GbEmu *gb) {
	uint16_t bg_palette[4], obj0_palette[4], obj1_palette[4];
	uint8_t bg_colors[GB_SCREEN_W];
	uint32_t covered_words[GB_SCREEN_W / 4];
	uint8_t *sprite_covered = (uint8_t *)covered_words;
	int x, y, i, v, visible[40], visible_count = 0;
	uint8_t lcdc = gb->io[0x40];
	int height = (lcdc & 4) ? 16 : 8;
	if (!(lcdc & 0x80)) {
		for (i = 0; i < GB_SCREEN_W * GB_SCREEN_H; i++) gb->pixels[i] = 0x7FFF;
		return;
	}
	make_palette(bg_palette, gb->io[0x47]);
	if (lcdc & 2) {
		make_palette(obj0_palette, gb->io[0x48]);
		make_palette(obj1_palette, gb->io[0x49]);
	}
	/* Most of the 40 OAM entries are normally parked off-screen.  Find the ones that
	 * can touch any scanline once, in OAM order, instead of testing all 40 per line. */
	if (lcdc & 2) {
		for (i = 0; i < 40; i++) {
			int sy = (int)gb->oam[i * 4] - 16;
			if (sy + height > 0 && sy < GB_SCREEN_H) visible[visible_count++] = i;
		}
	}
	if (lcdc & 1)
		bg_cache_refresh(gb, (lcdc & 8) ? 0x1C00 : 0x1800, (lcdc & 0x10) ? 0x0800 : 0x0000, bg_palette);
	for (y = 0; y < GB_SCREEN_H; y++) {
		uint16_t *pixels = &gb->pixels[y * GB_SCREEN_W];
		int sprite_indices[10], sprite_count = 0, bg_priority = 0;

		/* Sprite selection is a scanline operation on the DMG.  Avoid touching OAM
		 * at all when OBJ rendering is disabled, and retain the first ten OAM hits. */
		if (lcdc & 2) {
			for (v = 0; v < visible_count && sprite_count < 10; v++) {
				int sy;
				i = visible[v];
				sy = (int)gb->oam[i * 4] - 16;
				if (y >= sy && y < sy + height) {
					sprite_indices[sprite_count++] = i;
					if (gb->oam[i * 4 + 3] & 0x80) bg_priority = 1;
				}
			}
		}

		if (lcdc & 1) {
			int scx = gb->io[0x43];
			int scy = (y + gb->io[0x42]) & 255;
			int map = (lcdc & 8) ? 0x1C00 : 0x1800;
			int base = (lcdc & 0x10) ? 0x0800 : 0x0000;
			int window_x = (int)gb->io[0x4B] - 7;
			int window = (lcdc & 0x20) && y >= gb->io[0x4A] && window_x < GB_SCREEN_W;
			if (!bg_priority) {
				/* Fast path: the BG comes straight from the cache.  No sprite on this
				 * line looks at BG colour indices, so they need not be produced. */
				const uint16_t *row = &gb->bg_cache[scy * 256];
				if (window) {
					int split = window_x < 0 ? 0 : window_x;
					copy_bg_line(pixels, row, scx, split);
					render_bg_span(gb, pixels, bg_colors, split, GB_SCREEN_W, split - window_x,
						y - gb->io[0x4A], (lcdc & 0x40) ? 0x1C00 : 0x1800, base, bg_palette);
				} else {
					copy_bg_line(pixels, row, scx, GB_SCREEN_W);
				}
			} else if (window) {
				int split = window_x < 0 ? 0 : window_x;
				render_bg_span(gb, pixels, bg_colors, 0, split, scx, scy, map, base, bg_palette);
				render_bg_span(gb, pixels, bg_colors, split, GB_SCREEN_W, split - window_x,
					y - gb->io[0x4A], (lcdc & 0x40) ? 0x1C00 : 0x1800, base, bg_palette);
			} else {
				render_bg_span(gb, pixels, bg_colors, 0, GB_SCREEN_W, scx, scy, map, base, bg_palette);
			}
		} else {
			for (x = 0; x < GB_SCREEN_W; x++) {
				bg_colors[x] = 0;
				pixels[x] = bg_palette[0];
			}
		}

		if (sprite_count) {
			for (i = 0; i < GB_SCREEN_W / 4; i++) covered_words[i] = 0;
			/* DMG OBJ priority is smaller X first, then lower OAM index. Selection
			 * remains OAM-ordered above; this insertion sort only orders its ten hits. */
			for (i = 1; i < sprite_count; i++) {
				int n = sprite_indices[i];
				int j = i;
				while (j > 0 && gb->oam[n * 4 + 1] < gb->oam[sprite_indices[j - 1] * 4 + 1]) {
					sprite_indices[j] = sprite_indices[j - 1];
					j--;
				}
				sprite_indices[j] = n;
			}
			for (i = 0; i < sprite_count; i++) {
				int n = sprite_indices[i], off = n * 4;
				int sx = (int)gb->oam[off + 1] - 8;
				int sy = (int)gb->oam[off] - 16;
				int tile = gb->oam[off + 2];
				int dy = y - sy;
				uint8_t flags = gb->oam[off + 3];
				uint8_t lo, hi;
				if (lcdc & 4) tile &= 0xFE;
				if (flags & 0x40) dy = height - 1 - dy;
				if (dy >= 8) { tile++; dy -= 8; }
				lo = gb->vram[tile * 16 + dy * 2];
				hi = gb->vram[tile * 16 + dy * 2 + 1];
				for (x = 0; x < 8; x++) {
					int screen_x = sx + x;
					int bit = (flags & 0x20) ? x : 7 - x;
					uint8_t color;
					if (screen_x < 0 || screen_x >= GB_SCREEN_W || sprite_covered[screen_x]) continue;
					color = (uint8_t)(((hi >> bit) & 1) << 1 | ((lo >> bit) & 1));
					if (!color) continue;
					/* An OBJ behind a nonzero BG pixel still claims OBJ priority, so a
					 * lower-priority OBJ cannot show through it. */
					sprite_covered[screen_x] = 1;
					if (!(flags & 0x80) || !bg_colors[screen_x])
						pixels[screen_x] = (flags & 0x10) ? obj1_palette[color] : obj0_palette[color];
				}
			}
		}
	}
}

static void render(GbEmu *gb) {
	render_frame(gb);
	gb->video_dirty = 0;
	gb->frame_changed = 1;
}

static void update_stat(GbEmu *gb) {
	uint8_t stat = (uint8_t)(gb->io[0x41] & 0x78);
	uint8_t mode;
	uint8_t line;
	if (!(gb->io[0x40] & 0x80)) mode = 0;
	else if (gb->io[0x44] >= 144) mode = 1;
	else if (gb->ppu_counter < 80) mode = 2;
	else if (gb->ppu_counter < 252) mode = 3;
	else mode = 0;
	if (gb->io[0x44] == gb->io[0x45]) stat |= 4;
	stat |= mode;
	gb->io[0x41] = stat;
	line = (uint8_t)(((mode == 0) && (stat & 8)) || ((mode == 1) && (stat & 0x10)) ||
		((mode == 2) && (stat & 0x20)) || ((stat & 4) && (stat & 0x40)));
	if (line && !gb->stat_line) gb->io[0x0F] |= 2;
	gb->stat_line = line;
}

/* Return the first cycle at which TIMA could overflow.  HALT can jump directly
 * to that point, but must not pass it: the resulting timer request may wake it. */
static int cycles_until_timer_overflow(const GbEmu *gb) {
	static const int periods[4] = {1024, 16, 64, 256};
	int period, increments;
	if (!(gb->io[0x07] & 4)) return 0x7FFFFFFF;
	period = periods[gb->io[0x07] & 3];
	/* A TAC frequency change is normalized by the instruction's following tick.
	 * Keep this defensive case bounded if a host-side diagnostic changed it directly. */
	if (gb->timer_counter >= period) return 4;
	increments = 256 - gb->io[0x05];
	return period - gb->timer_counter + (increments - 1) * period;
}

/* PPU mode and LY changes feed STAT's edge detector, even when the current
 * mode's interrupt is disabled.  Do not batch HALT across any such transition. */
static int cycles_until_ppu_transition(const GbEmu *gb) {
	if (!(gb->io[0x40] & 0x80)) return 0x7FFFFFFF;
	if (gb->ppu_counter < 80) return 80 - gb->ppu_counter;
	if (gb->ppu_counter < 252) return 252 - gb->ppu_counter;
	return 456 - gb->ppu_counter;
}

static void tick_timer(GbEmu *gb, int cycles) {
	static const int periods[4] = {1024, 16, 64, 256};
	static const unsigned shifts[4] = {10, 4, 6, 8};
	int period, ticks, to_overflow, repeat, total;
	unsigned shift;
	uint8_t tima, tma;
	if (!(gb->io[0x07] & 4)) return;
	period = periods[gb->io[0x07] & 3];
	total = gb->timer_counter + cycles;
	/* Most instructions do not reach a timer edge. All four periods are
	 * powers of two: avoid a MIPS divide/remainder on every CPU instruction. */
	if (total < period) {
		gb->timer_counter = (uint16_t)total;
		return;
	}
	shift = shifts[gb->io[0x07] & 3];
	ticks = (int)((unsigned)total >> shift);
	gb->timer_counter = (uint16_t)(total & (period - 1));
	if (!ticks) return;
	tima = gb->io[0x05];
	to_overflow = 256 - tima;
	if (ticks < to_overflow) {
		gb->io[0x05] = (uint8_t)(tima + ticks);
		return;
	}
	/* This is algebraically the same sequence as incrementing TIMA once per
	 * period and immediately reloading TMA on each wrap, without making a
	 * halted high-frequency timer turn every idle batch back into a loop. */
	ticks -= to_overflow;
	tma = gb->io[0x06];
	repeat = 256 - tma;
	gb->io[0x05] = (uint8_t)(tma + (ticks < repeat ? ticks : ticks % repeat));
	gb->io[0x0F] |= 4;
}

static void tick(GbEmu *gb, int cycles) {
	gb->div_counter = (uint16_t)(gb->div_counter + cycles);
	tick_timer(gb, cycles);
	if (!(gb->io[0x40] & 0x80)) {
		gb->io[0x44] = 0; gb->ppu_counter = 0; update_stat(gb); gb->ppu_dirty = 0; return;
	}
	{
		/* Mode and LY only change at 80/252/456 within a line, and update_stat is
		 * idempotent in between, so skip it unless a boundary is crossed or a
		 * STAT-relevant register was written. */
		int pc = gb->ppu_counter, total = pc + cycles;
		int next = pc < 80 ? 80 : (pc < 252 ? 252 : 456);
		if (total < next && !gb->ppu_dirty) {
			gb->ppu_counter = (uint16_t)total;
			return;
		}
	}
	gb->ppu_counter = (uint16_t)(gb->ppu_counter + cycles);
	while (gb->ppu_counter >= 456) {
		gb->ppu_counter = (uint16_t)(gb->ppu_counter - 456);
		if (++gb->io[0x44] == 144) {
			gb->io[0x0F] |= 1;
			if (gb->video_dirty) render(gb);
			/* Frame pacing is owned by gb_emu_run_frame's fixed cycle budget. */
		} else if (gb->io[0x44] > 153) {
			gb->io[0x44] = 0;
		}
	}
	update_stat(gb);
	gb->ppu_dirty = 0;
}

/* A halted CPU normally costs one host dispatch every four cycles.  Advance it
 * directly to the nearest hardware transition instead.  The caller has already
 * ruled out enabled pending requests and deferred EI, so no CPU-visible action
 * can occur before the selected timer overflow or PPU mode/LY transition. */
static int halted_idle_cycles(const GbEmu *gb, int remaining) {
	int cycles = cycles_until_timer_overflow(gb);
	int ppu_cycles = cycles_until_ppu_transition(gb);
	/* With no STAT interrupt source enabled the PPU can only wake the CPU at the
	 * VBlank edge, and the intermediate mode changes are unobservable (update_stat
	 * never raises IF bit 1).  Jump straight to VBlank instead of stopping at every
	 * line's 80/252/456 mode boundary.  A timer overflow only needs to stop the
	 * jump if the timer interrupt is enabled; otherwise tick_timer applies it in bulk.
	 * Chunks stay under 64K cycles because ppu_counter is 16 bits wide. */
	if ((gb->io[0x40] & 0x80) && !(gb->io[0x41] & 0x78)) {
		int ly = gb->io[0x44];
		ppu_cycles = (ly < 144 ? 144 - ly : 154 - ly + 144) * 456 - (int)gb->ppu_counter;
		if (ppu_cycles > 30000) ppu_cycles = 30000;
		if (!(gb->io[0x7F] & 4)) cycles = 0x7FFFFFFF;
	}
	if (ppu_cycles < cycles) cycles = ppu_cycles;
	if (remaining < cycles) cycles = remaining;
	return cycles > 0 ? cycles : 4;
}

/* Apply accumulated CPU cycles to the timer/PPU and recompute when the next
 * observable event (TIMA overflow, PPU mode/LY change) is due.  Between events
 * nothing the CPU can see changes, so this is exactly equivalent to ticking after
 * every instruction. */
static void flush_time(GbEmu *gb) {
	int c = gb->acc_cycles, t, p;
	if (c) {
		gb->acc_cycles = 0;
		tick(gb, c);
	}
	t = cycles_until_timer_overflow(gb);
	p = cycles_until_ppu_transition(gb);
	gb->next_event = (gb->ppu_dirty || p < t) ? (gb->ppu_dirty ? 0 : p) : t;
}

void gb_emu_invalidate_video(GbEmu *gb) {
	gb->video_dirty = 1;
	gb->bg_all_dirty = 1;
}

/* Cycles until anything the CPU could observe in the PPU/timer changes: the next
 * VBlank edge or timer overflow (or, if STAT interrupts are enabled, the next mode
 * boundary).  Used to bound idle-loop skipping so every event still lands in the
 * same iteration as it would have without skipping. */
static int idle_horizon(const GbEmu *gb, int remaining) {
	int e = remaining, t = cycles_until_timer_overflow(gb), p;
	if (t < e) e = t;
	if (gb->io[0x40] & 0x80) {
		if (gb->io[0x41] & 0x78) {
			p = cycles_until_ppu_transition(gb);
		} else {
			int ly = gb->io[0x44];
			p = (ly < 144 ? 144 - ly : 154 - ly + 144) * 456 - (int)gb->ppu_counter;
			if (p > 30000) p = 30000;
		}
		if (p < e) e = p;
	}
	return e;
}

/* If loop_check proved the current loop repeatable, return how many cycles of whole
 * iterations can be skipped (0 if none).  The caller has already accounted for the
 * instruction that closed the loop, so we are at the loop head. */
static int idle_skip(GbEmu *gb, int remaining) {
	int d = gb->idle_period, e, k, i;
	uint8_t pending = (uint8_t)(gb->io[0x0F] & gb->io[0x7F] & 0x1F);
	gb->idle_period = 0;
	if (d <= 0 || pending || gb->ime_delay || gb->halted) return 0;
	/* A hardware event can land exactly on the loop-closing instruction, after
	 * loop_check compared state.  If IF has moved since, the next iteration is not
	 * the same as the last one. */
	if (gb->io[0x0F] != gb->idle_if) return 0;
	flush_time(gb); /* bring timer/PPU current so the horizon is exact */
	if (gb->io[0x0F] != gb->idle_if) return 0;
	e = idle_horizon(gb, remaining);
	if (e <= d) return 0;
	k = (e - 1) / d; /* leave the final iteration, containing the event, to execute for real */
	if (k < 1) return 0;
	for (i = 0; i < 4; i++) gb->loop_cp[i].valid = 0;
	return k * d;
}

int gb_emu_init(GbEmu *gb, const uint8_t *rom, size_t rom_size) {
	if (!gb || !rom || rom_size < 0x150) return -1;
	memset(gb, 0, sizeof(*gb));
	gb->trace_enabled = 1;
	gb->rom = rom; gb->rom_size = rom_size; gb->rom_bank = 1;
	/* State left by the monochrome boot ROM immediately before cartridge entry. */
	gb->af = 0x01B0; gb->bc = 0x0013; gb->de = 0x00D8; gb->hl = 0x014D;
	gb->sp = 0xFFFE; gb->pc = 0x0100;
	gb->io[0x00] = 0xCF; gb->io[0x05] = 0x00; gb->io[0x06] = 0x00; gb->io[0x07] = 0x00;
	gb->io[0x10] = 0x80; gb->io[0x11] = 0xBF; gb->io[0x12] = 0xF3; gb->io[0x14] = 0xBF;
	gb->io[0x16] = 0x3F; gb->io[0x19] = 0xBF; gb->io[0x1A] = 0x7F; gb->io[0x1C] = 0x9F;
	gb->io[0x1E] = 0xBF; gb->io[0x20] = 0xFF; gb->io[0x23] = 0xBF; gb->io[0x24] = 0x77;
	gb->io[0x25] = 0xF3; gb->io[0x26] = 0xF1;
	remap_all(gb);
	gb->ppu_dirty = 1; /* first tick must recompute STAT from the power-on value */
	gb->bg_all_dirty = 1;
	gb->next_event = 0;
	gb->io[0x40] = 0x91; gb->io[0x41] = 0x85; gb->io[0x44] = 0; gb->io[0x47] = 0xFC;
	gb->io[0x48] = 0xFF; gb->io[0x49] = 0xFF; gb->io[0x4A] = 0; gb->io[0x4B] = 0;
	render(gb);
	return 0;
}

const uint16_t *gb_emu_run_frame(GbEmu *gb, uint8_t buttons) {
	if (buttons != gb->previous_buttons) {
		gb->io[0x0F] |= 0x10;
		gb->previous_buttons = buttons;
	}
	int elapsed = 0, cp;
	uint32_t steps = 0, idle = 0;
	for (cp = 0; cp < 4; cp++) gb->loop_cp[cp].valid = 0;
	gb->idle_period = 0;

	gb->buttons = buttons;
	/* A Game Boy frame is 154 scanlines of 456 CPU cycles.  Waiting only for
	 * a VBlank edge is not viable here: Pokémon deliberately turns the LCD
	 * off during its boot setup, and disabled LCD hardware never emits that
	 * edge.  Advance a full, bounded emulated frame instead so setup code
	 * continues and the PS1 frontend can continue presenting frames. */
	while (elapsed < 70224) {
		uint8_t pending = (uint8_t)(gb->io[0x0F] & gb->io[0x7F] & 0x1F);
		int cycles;
		/* EI becomes effective only after the following instruction boundary.
		 * Let step consume that boundary before batching a HALT, and let step
		 * handle every enabled request so its wake/service ordering is unchanged. */
		gb->cyc_step = gb->cyc_total;
		if (gb->halted && !gb->ime_delay && !pending) {
			if (gb->acc_cycles) flush_time(gb);
			cycles = halted_idle_cycles(gb, 70224 - elapsed);
			idle += (uint32_t)cycles;
			gb->halt_count++;
		} else {
			cycles = step(gb, pending);
			steps++;
		}
		gb->acc_cycles += cycles;
		gb->cyc_total += (uint32_t)cycles;
		if (gb->acc_cycles >= gb->next_event)
			flush_time(gb);
		elapsed += cycles;
		if (gb->idle_period) {
			int skipped = idle_skip(gb, 70224 - elapsed);
			if (skipped) {
				gb->acc_cycles += skipped;
				gb->cyc_total += (uint32_t)skipped;
				elapsed += skipped;
				idle += (uint32_t)skipped;
				if (gb->acc_cycles >= gb->next_event)
					flush_time(gb);
			}
		}
		if (gb->fault)
			break;
	}
	flush_time(gb); /* leave timer/PPU state current for the caller */
	gb->frame_steps = steps;
	gb->frame_idle_cycles = idle;
	return gb->pixels;
}
