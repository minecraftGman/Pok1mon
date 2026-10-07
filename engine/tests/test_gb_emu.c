#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "gb_emu.h"

static void run_basic_program(void) {
	uint8_t rom[0x100000];
	GbEmu gb;
	memset(rom, 0, sizeof(rom));
	/* LD A,$0F; ADD A,$01; LD ($FF80),A; HALT */
	rom[0x100] = 0x3E; rom[0x101] = 0x0F;
	rom[0x102] = 0xC6; rom[0x103] = 0x01;
	rom[0x104] = 0xEA; rom[0x105] = 0x80; rom[0x106] = 0xFF;
	rom[0x107] = 0x76;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	gb_emu_run_frame(&gb, 0);
	assert(gb.hram[0] == 0x10);
	assert((gb.af & 0xF0) == 0x20); /* half carry; zero, subtract, carry clear */
}

static void switches_mbc3_rom_banks(void) {
	uint8_t rom[0x100000];
	GbEmu gb;
	memset(rom, 0, sizeof(rom));
	/* LD A,$02; LD ($2000),A; LD A,($4000); LD ($FF80),A; HALT */
	rom[0x100] = 0x3E; rom[0x101] = 0x02;
	rom[0x102] = 0xEA; rom[0x103] = 0x00; rom[0x104] = 0x20;
	rom[0x105] = 0xFA; rom[0x106] = 0x00; rom[0x107] = 0x40;
	rom[0x108] = 0xEA; rom[0x109] = 0x80; rom[0x10A] = 0xFF;
	rom[0x10B] = 0x76;
	rom[2 * 0x4000] = 0x5A;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	gb_emu_run_frame(&gb, 0);
	assert(gb.hram[0] == 0x5A);
}

static void progresses_when_lcd_is_disabled(void) {
	uint8_t rom[0x100000];
	GbEmu gb;
	memset(rom, 0, sizeof(rom));
	/* LD A,$00; LDH ($40),A; LD A,$5A; LD ($FF80),A; HALT.
	 * Pokémon uses the same LCD-off state while it prepares startup video. */
	rom[0x100] = 0x3E; rom[0x101] = 0x00;
	rom[0x102] = 0xE0; rom[0x103] = 0x40;
	rom[0x104] = 0x3E; rom[0x105] = 0x5A;
	rom[0x106] = 0xEA; rom[0x107] = 0x80; rom[0x108] = 0xFF;
	rom[0x109] = 0x76;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	gb_emu_run_frame(&gb, 0);
	assert((gb.io[0x40] & 0x80) == 0);
	assert(gb.hram[0] == 0x5A);
}

static void records_unsupported_opcode(void) {
	uint8_t rom[0x100000];
	GbEmu gb;
	memset(rom, 0, sizeof(rom));
	/* $D3 is an undocumented LR35902 opcode. A valid Pokémon ROM should never
	 * execute it, so preserve its location for the PS1-side diagnostic. */
	rom[0x100] = 0xD3;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	gb_emu_run_frame(&gb, 0);
	assert(gb.fault == 1);
	assert(gb.fault_opcode == 0xD3);
	assert(gb.fault_pc == 0x0100);
}

static void traces_rst38_origin(void) {
	uint8_t rom[0x100000];
	GbEmu gb;
	memset(rom, 0, sizeof(rom));
	/* RST $38 pushes the byte immediately after itself, then starts executing
	 * the restart-vector routine. Keep that routine halted so the recorded
	 * provenance can be asserted after a full frame budget. */
	rom[0x100] = 0xFF;
	rom[0x038] = 0x76;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	gb_emu_run_frame(&gb, 0);
	assert(gb.vector38_entry_seen == 1);
	assert(gb.vector38_entry_prev_pc == 0x0100);
	assert(gb.vector38_entry_prev_opcode == 0xFF);
	assert(gb.rst38_first_seen == 1);
	assert(gb.rst38_first_source_pc == 0x0100);
	assert(gb.rst38_first_return_pc == 0x0101);
	assert(gb.rst38_source_pc == 0x0100);
	assert(gb.rst38_return_pc == 0x0101);
	assert(gb.rst38_count == 1);
	assert(gb.last_pc == 0x0038);
	assert(gb.last_opcode == 0x76);
	assert(gb.sp == 0xFFFC);
}

static void preserves_first_rst38_origin_in_recursive_vector(void) {
	uint8_t rom[0x100000];
	GbEmu gb;
	memset(rom, 0, sizeof(rom));
	/* An $FF at the restart vector makes each RST $38 call itself. The first
	 * origin must survive, while the latest event describes the recursive loop. */
	rom[0x100] = 0xFF;
	rom[0x038] = 0xFF;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	gb_emu_run_frame(&gb, 0);
	assert(gb.vector38_entry_seen == 1);
	assert(gb.vector38_entry_prev_pc == 0x0100);
	assert(gb.vector38_entry_prev_opcode == 0xFF);
	assert(gb.rst38_first_seen == 1);
	assert(gb.rst38_first_source_pc == 0x0100);
	assert(gb.rst38_first_return_pc == 0x0101);
	assert(gb.rst38_source_pc == 0x0038);
	assert(gb.rst38_return_pc == 0x0039);
	assert(gb.rst38_count == 0x1125);
	assert(gb.last_pc == 0x0038);
	assert(gb.last_opcode == 0xFF);
	assert(gb.sp == 0xDDB4);
}

static void traces_direct_entry_to_rst38_vector(void) {
	uint8_t rom[0x100000];
	GbEmu gb;
	memset(rom, 0, sizeof(rom));
	/* A non-RST control transfer into the vector must retain the predecessor,
	 * while correctly reporting that no RST $38 executed. */
	rom[0x100] = 0xC3;
	rom[0x101] = 0x38;
	rom[0x102] = 0x00;
	rom[0x038] = 0x76;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	gb_emu_run_frame(&gb, 0);
	assert(gb.vector38_entry_seen == 1);
	assert(gb.vector38_entry_prev_pc == 0x0100);
	assert(gb.vector38_entry_prev_opcode == 0xC3);
	assert(gb.rst38_first_seen == 0);
	assert(gb.rst38_count == 0);
	assert(gb.last_pc == 0x0038);
	assert(gb.last_opcode == 0x76);
	assert(gb.sp == 0xFFFE);
}

static void relative_jumps_use_post_operand_pc(void) {
	static const uint8_t opcodes[] = {0x18, 0x20, 0x28, 0x30, 0x38};
	static const int offsets[] = {0, 1, 2, 127, -3, -4, -128};
	uint8_t rom[0x8000];
	GbEmu gb;
	size_t op, offset;
	unsigned flags;
	for (op = 0; op < sizeof(opcodes); op++) {
		for (offset = 0; offset < sizeof(offsets) / sizeof(offsets[0]); offset++) {
			for (flags = 0; flags < 16; flags++) {
				uint16_t target = (uint16_t)(0x0102 + offsets[offset]);
				uint8_t f = (uint8_t)(flags << 4);
				int taken = op == 0 || (op == 1 && !(f & 0x80)) ||
					(op == 2 && (f & 0x80)) || (op == 3 && !(f & 0x10)) ||
					(op == 4 && (f & 0x10));
				/* Trap a one-byte-early target instead of letting NOPs hide it.
				 * Both the taken target and the fall-through path halt. */
				memset(rom, 0xD3, sizeof(rom));
				rom[0x100] = opcodes[op];
				rom[0x101] = (uint8_t)offsets[offset];
				rom[0x102] = 0x76;
				rom[target] = 0x76;
				assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
				gb.af = (uint16_t)(0x5A00 | f);
				gb.io[0x40] = 0; /* No rendering needed for CPU-only checks. */
				gb_emu_run_frame(&gb, 0);
				assert(gb.fault == 0);
				assert(gb.halted == 1);
				assert(gb.last_pc == (taken ? target : 0x0102));
				assert(gb.pc == (uint16_t)(gb.last_pc + 1));
				assert(gb.af == (uint16_t)(0x5A00 | f));
				assert(gb.sp == 0xFFFE);
			}
		}
	}
}

static void relative_jump_self_loop_and_wrap(void) {
	uint8_t rom[0x8000];
	GbEmu gb;
	memset(rom, 0xD3, sizeof(rom));
	rom[0x100] = 0x18; rom[0x101] = 0xFE; /* JR -2 stays at $0100. */
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	gb.io[0x40] = 0;
	gb_emu_run_frame(&gb, 0);
	assert(gb.fault == 0);
	assert(gb.pc == 0x0100);
	assert(gb.halted == 0);
	assert(gb.last_pc == 0x0100);
	assert(gb.sp == 0xFFFE);

	/* Fetch the operand at $FFFF: the post-fetch PC wraps to $0000,
	 * then adding +2 must land on the HALT at $0002, not $0001. */
	rom[0x002] = 0x76;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	gb.io[0x40] = 0;
	gb.pc = 0xFFFE;
	gb.hram[0x7E] = 0x18;
	gb.io[0x7F] = 0x02;
	gb_emu_run_frame(&gb, 0);
	assert(gb.fault == 0);
	assert(gb.halted == 1);
	assert(gb.last_pc == 0x0002);
	assert(gb.pc == 0x0003);
	assert(gb.sp == 0xFFFE);
}

static void freezes_instruction_history_before_first_rst(void) {
	uint8_t rom[0x8000];
	GbEmu gb;
	GbTrace saved[GB_TRACE_LEN];
	unsigned i;
	uint8_t next;
	uint16_t rst_count;
	memset(rom, 0, sizeof(rom));
	/* Twelve NOPs wrap the ring, then LD HL,$0008; JP HL; RST $38.
	 * Trace must retain the jump, not fill up with recursive vector calls. */
	rom[0x10C] = 0x21; rom[0x10D] = 0x08; rom[0x10E] = 0x00;
	rom[0x10F] = 0xE9;
	rom[0x008] = 0xFF; rom[0x038] = 0xFF;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	assert(gb.trace_count == 0 && gb.trace_frozen == 0);
	gb.io[0x40] = 0;
	gb.sp = 0xDFFE;
	gb.wram[0x1FFE] = 0x34; gb.wram[0x1FFF] = 0x12;
	gb_emu_run_frame(&gb, 0);
	assert(gb.trace_frozen == 1 && gb.trace_count == GB_TRACE_LEN);
	for (i = 0; i < GB_TRACE_LEN; i++) {
		const GbTrace *t = &gb.trace[(gb.trace_next + i) % GB_TRACE_LEN];
		uint16_t expected = i < 6 ? (uint16_t)(0x107 + i) : (i == 6 ? 0x10F : 0x008);
		assert(t->pc == expected);
		assert(t->sp == 0xDFFE);
		assert(t->stack_word == 0x1234);
		assert(t->bank == 1);
		assert(t->hl == (i < 6 ? 0x014D : 0x0008));
		assert(t->opcode == (i < 5 ? 0 : (i == 5 ? 0x21 : (i == 6 ? 0xE9 : 0xFF))));
	}
	memcpy(saved, gb.trace, sizeof(saved));
	next = gb.trace_next;
	rst_count = gb.rst38_count;
	gb_emu_run_frame(&gb, 0);
	assert(gb.rst38_count == (uint16_t)(rst_count + 4389)); /* 70224 / 16 */
	assert(gb.rst38_source_pc == 0x0038);
	assert(memcmp(saved, gb.trace, sizeof(saved)) == 0);
	assert(gb.trace_next == next);
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	assert(gb.trace_count == 0 && gb.trace_frozen == 0 && gb.trace_next == 0);
}

static void completes_hram_dma_delay(void) {
	uint8_t rom[0x8000];
	GbEmu gb;
	/* LD A,$C0; LDH ($46),A; LD A,$28; DEC A; JR NZ,-3; RET.
	 * This places the delay instructions at $FF86/$FF87, as in the trace. */
	static const uint8_t dma[] = {0x3E, 0xC0, 0xE0, 0x46, 0x3E, 0x28,
		0x3D, 0x20, 0xFD, 0xC9};
	memset(rom, 0, sizeof(rom));
	rom[0x100] = 0xCD; rom[0x101] = 0x80; rom[0x102] = 0xFF;
	rom[0x103] = 0x76;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	gb.trace_enabled = 0; /* Normal PS1 gameplay path must not populate the ring. */
	memcpy(gb.hram, dma, sizeof(dma));
	gb.io[0x40] = 0;
	gb.wram[0] = 0x5A;
	gb_emu_run_frame(&gb, 0);
	assert(gb.fault == 0 && gb.rst38_first_seen == 0);
	assert(gb.halted == 1 && gb.last_pc == 0x0103);
	assert(gb.sp == 0xFFFE);
	assert((gb.af >> 8) == 0);
	assert(gb.oam[0] == 0x5A);
	assert(gb.trace_count == 0 && gb.trace_next == 0 && gb.trace_frozen == 0);
}

/* EI is delayed across the following HALT instruction.  The timer overflow must
 * wake the CPU at its exact edge, then be serviced with IME enabled rather than
 * being skipped by an idle-cycle batch. */
static void wakes_halt_on_timer_after_ei_delay(void) {
	uint8_t rom[0x8000];
	GbEmu gb;
	memset(rom, 0, sizeof(rom));
	/* DI; TIMA=$FE; TMA=$00; TAC=enable, 16 cycles; EI; HALT. */
	rom[0x100] = 0xF3;
	rom[0x101] = 0x3E; rom[0x102] = 0xFE;
	rom[0x103] = 0xE0; rom[0x104] = 0x05;
	rom[0x105] = 0x3E; rom[0x106] = 0x00;
	rom[0x107] = 0xE0; rom[0x108] = 0x06;
	rom[0x109] = 0x3E; rom[0x10A] = 0x05;
	rom[0x10B] = 0xE0; rom[0x10C] = 0x07;
	rom[0x10D] = 0xFB; rom[0x10E] = 0x76;
	/* Timer handler disables its source before halting, making the final state
	 * unambiguous after the rest of the frame budget is consumed. */
	rom[0x050] = 0x3E; rom[0x051] = 0x00;
	rom[0x052] = 0xE0; rom[0x053] = 0x07;
	rom[0x054] = 0x3E; rom[0x055] = 0xA5;
	rom[0x056] = 0xEA; rom[0x057] = 0x80; rom[0x058] = 0xFF;
	rom[0x059] = 0x76;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	gb.io[0x7F] = 0x04;
	gb_emu_run_frame(&gb, 0);
	assert(gb.hram[0] == 0xA5);
	assert(gb.halted == 1);
	assert(gb.ime == 0 && gb.ime_delay == 0);
	assert((gb.io[0x07] & 4) == 0);
}

/* Mode 0's STAT edge occurs after mode 2 then mode 3.  A HALT batch must visit
 * both PPU transitions; otherwise it would miss the edge and never execute the
 * post-HALT code while IME is disabled. */
static void wakes_halt_on_stat_mode_transition(void) {
	uint8_t rom[0x8000];
	GbEmu gb;
	memset(rom, 0, sizeof(rom));
	rom[0x100] = 0x76;
	rom[0x101] = 0x3E; rom[0x102] = 0x00;
	rom[0x103] = 0xEA; rom[0x104] = 0xFF; rom[0x105] = 0xFF; /* Disable IE. */
	rom[0x106] = 0x3E; rom[0x107] = 0x5A;
	rom[0x108] = 0xEA; rom[0x109] = 0x80; rom[0x10A] = 0xFF;
	rom[0x10B] = 0x76;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	gb.io[0x41] = 0x08; /* STAT mode 0 interrupt enabled. */
	gb.io[0x7F] = 0x02;
	gb_emu_run_frame(&gb, 0);
	assert(gb.hram[0] == 0x5A);
	assert(gb.halted == 1);
	assert((gb.io[0x0F] & 0x02) != 0);
	assert(gb.io[0x7F] == 0);
}

/* High-frequency timers are common during delay loops.  With LCD disabled the
 * CPU spends almost a whole frame halted, exercising the bulk timer advance and
 * its repeated TMA reloads without a PPU transition limiting the batch size. */
static void advances_high_frequency_timer_while_halted(void) {
	uint8_t rom[0x8000];
	GbEmu gb;
	memset(rom, 0, sizeof(rom));
	rom[0x100] = 0x76;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	gb.io[0x40] = 0;
	gb.io[0x05] = 0xFE;
	gb.io[0x06] = 0xA0;
	gb.io[0x07] = 0x05; /* enabled, 16-cycle period */
	gb_emu_run_frame(&gb, 0);
	/* 70,224 / 16 = 4,389 increments.  Starting at $FE, the first wrap reloads
	 * $A0 and the remaining 4,387 increments leave $E3. */
	assert(gb.io[0x05] == 0xE3);
	assert((gb.io[0x0F] & 0x04) != 0);
	assert(gb.halted == 1);
}

static void renders_scrolled_background_and_window(void) {
	uint8_t rom[0x8000];
	GbEmu gb;
	const uint16_t *pixels;
	int row;
	memset(rom, 0, sizeof(rom));
	rom[0x100] = 0x76;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	/* Tile 1 repeats colors 0,1,2,3; tile 2 is solid color 2. */
	for (row = 0; row < 8; row++) {
		gb.vram[0x10 + row * 2] = 0x55;
		gb.vram[0x10 + row * 2 + 1] = 0x33;
		gb.vram[0x20 + row * 2] = 0x00;
		gb.vram[0x20 + row * 2 + 1] = 0xFF;
	}
	memset(&gb.vram[0x1800], 1, 0x400);
	memset(&gb.vram[0x1C00], 2, 0x400);
	gb.io[0x40] = 0xF1; /* LCD, BG, unsigned tiles, and window using $9C00. */
	gb.io[0x42] = 0;
	gb.io[0x43] = 3;
	gb.io[0x47] = 0xE4;
	gb.io[0x4A] = 10;
	gb.io[0x4B] = 12; /* Window begins at screen X 5. */
	gb_emu_invalidate_video(&gb); /* direct pokes bypass the CPU write path */
	pixels = gb_emu_run_frame(&gb, 0);
	assert(pixels == gb.pixels);
	assert(pixels[9 * GB_SCREEN_W] == 0x0000);       /* BG source X 3, color 3. */
	assert(pixels[9 * GB_SCREEN_W + 1] == 0x7FFF);   /* BG source X 4, color 0. */
	assert(pixels[10 * GB_SCREEN_W + 4] == 0x0000);  /* Last BG pixel before window. */
	assert(pixels[10 * GB_SCREEN_W + 5] == 0x2D6B);  /* Window tile color 2. */
}

static void renders_dmg_sprite_priority_and_disable(void) {
	uint8_t rom[0x8000];
	GbEmu gb;
	const uint16_t *pixels;
	int row;
	memset(rom, 0, sizeof(rom));
	rom[0x100] = 0x76;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	/* BG tile 0 is color 1, sprite tile 1 is color 2, tile 2 is color 3. */
	for (row = 0; row < 8; row++) {
		gb.vram[row * 2] = 0xFF;
		gb.vram[row * 2 + 1] = 0x00;
		gb.vram[0x10 + row * 2] = 0x00;
		gb.vram[0x10 + row * 2 + 1] = 0xFF;
		gb.vram[0x20 + row * 2] = 0xFF;
		gb.vram[0x20 + row * 2 + 1] = 0xFF;
	}
	gb.io[0x40] = 0x93; /* LCD, BG, unsigned tiles, 8x8 OBJ. */
	gb.io[0x47] = gb.io[0x48] = gb.io[0x49] = 0xE4;
	/* OAM entry 1 has a smaller X than entry 0, so it wins their overlap. */
	gb.oam[0] = 16; gb.oam[1] = 38; gb.oam[2] = 1;
	gb.oam[4] = 16; gb.oam[5] = 34; gb.oam[6] = 2;
	/* A nontransparent OBJ behind a nonzero BG pixel must not replace the BG. */
	gb.oam[8] = 16; gb.oam[9] = 48; gb.oam[10] = 2; gb.oam[11] = 0x80;
	gb_emu_invalidate_video(&gb); /* direct pokes bypass the CPU write path */
	pixels = gb_emu_run_frame(&gb, 0);
	assert(pixels[30] == 0x0000); /* Smaller-X entry 1 (color 3), not entry 0. */
	assert(pixels[40] == 0x56B5); /* BG color 1 remains in front of entry 2. */
	gb.io[0x40] &= (uint8_t)~2;
	gb_emu_invalidate_video(&gb);
	pixels = gb_emu_run_frame(&gb, 0);
	assert(pixels[30] == 0x56B5); /* OBJ disable removes every sprite overlay. */
}

/* Frames with no VRAM/OAM/LCD-register change must not be re-rendered (the PS1
 * frontend then also skips the texture upload); any real change must be. */
static void rerenders_only_when_video_state_changes(void) {
	uint8_t rom[0x8000];
	GbEmu gb;
	memset(rom, 0, sizeof(rom));
	/* LD A,$00; LD ($9800),A  (same value as power-on: no change)
	 * LD A,$07; LD ($8000),A  (new tile data: change)  ; HALT */
	rom[0x100] = 0x3E; rom[0x101] = 0x00; rom[0x102] = 0xEA; rom[0x103] = 0x00; rom[0x104] = 0x98;
	rom[0x105] = 0x76;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	assert(gb.frame_changed == 1); /* init renders once */
	gb.frame_changed = 0;
	gb_emu_run_frame(&gb, 0);
	assert(gb.frame_changed == 0); /* identical VRAM write: no re-render */
	gb_emu_run_frame(&gb, 0);
	assert(gb.frame_changed == 0); /* idle frame: still nothing to draw */
	memset(rom, 0, sizeof(rom));
	rom[0x100] = 0x3E; rom[0x101] = 0x07; rom[0x102] = 0xEA; rom[0x103] = 0x00; rom[0x104] = 0x80;
	rom[0x105] = 0x76;
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	gb.frame_changed = 0;
	gb_emu_run_frame(&gb, 0);
	assert(gb.frame_changed == 1); /* real VRAM change is rendered */
	assert(gb.video_dirty == 0);
}

/* A loop polling a flag that only the VBlank handler sets is provably idle: the
 * core must skip whole iterations (few instructions executed, most of the frame
 * accounted as idle) yet still wake on time and see the flag. */
static void idle_polling_loop_is_skipped_but_exact(void) {
	uint8_t rom[0x8000];
	GbEmu gb;
	memset(rom, 0, sizeof(rom));
	/* VBlank handler: LD A,1; LDH ($80),A; RETI */
	rom[0x40] = 0x3E; rom[0x41] = 0x01; rom[0x42] = 0xE0; rom[0x43] = 0x80; rom[0x44] = 0xD9;
	rom[0x100] = 0x3E; rom[0x101] = 0x01; rom[0x102] = 0xE0; rom[0x103] = 0xFF; /* IE = VBlank */
	rom[0x104] = 0xFB;                                                           /* EI */
	rom[0x105] = 0xF0; rom[0x106] = 0x80;                                         /* loop: LDH A,($80) */
	rom[0x107] = 0xA7;                                                           /* AND A */
	rom[0x108] = 0x28; rom[0x109] = 0xFB;                                         /* JR Z,loop */
	rom[0x10A] = 0x18; rom[0x10B] = 0xFE;                                         /* JR $ */
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
	gb_emu_run_frame(&gb, 0);
	assert(gb.hram[0] == 1);                    /* the flag was seen: it woke on the VBlank */
	assert(gb.frame_steps < 400);               /* iterations were skipped, not executed */
	assert(gb.frame_idle_cycles > 60000);       /* ...and accounted as idle time */
	assert(gb.io[0x44] == 0 && gb.ppu_counter < 456); /* PPU position stays consistent */
}

int main(void) {
	run_basic_program();
	switches_mbc3_rom_banks();
	progresses_when_lcd_is_disabled();
	records_unsupported_opcode();
	traces_rst38_origin();
	preserves_first_rst38_origin_in_recursive_vector();
	traces_direct_entry_to_rst38_vector();
	relative_jumps_use_post_operand_pc();
	relative_jump_self_loop_and_wrap();
	freezes_instruction_history_before_first_rst();
	completes_hram_dma_delay();
	wakes_halt_on_timer_after_ei_delay();
	wakes_halt_on_stat_mode_transition();
	advances_high_frequency_timer_while_halted();
	renders_scrolled_background_and_window();
	renders_dmg_sprite_priority_and_disable();
	rerenders_only_when_video_state_changes();
	idle_polling_loop_is_skipped_but_exact();
	return 0;
}
