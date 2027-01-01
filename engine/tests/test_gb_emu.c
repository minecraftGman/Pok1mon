/* Host-side tests of the Game Boy runtime, using small hand-assembled programs. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "gb_emu.h"

static uint8_t rom[0x100000];
static GbEmu   gb;

/* Fresh machine with `code` at the entry point; the rest of the ROM is `fill`. */
static void boot(uint8_t fill, const uint8_t *code, size_t n) {
	memset(rom, fill, sizeof(rom));
	if (n) memcpy(rom + 0x100, code, n);
	assert(gb_emu_init(&gb, rom, sizeof(rom)) == 0);
}
#define BOOT(fill, ...) do { \
	static const uint8_t code_[] = {__VA_ARGS__}; \
	boot(fill, code_, sizeof(code_)); \
} while (0)

static uint8_t hram(int i) { return gb.io[0x80 + i]; }
static void lcd_off(void) { gb_emu_write(&gb, 0xFF40, 0); }

/* ---- CPU ---- */

static void runs_a_basic_program(void) {
	/* LD A,$0F; ADD A,$01; LD ($FF80),A; HALT */
	BOOT(0, 0x3E, 0x0F, 0xC6, 0x01, 0xEA, 0x80, 0xFF, 0x76);
	gb_emu_run_frame(&gb, 0);
	assert(hram(0) == 0x10);
	assert((gb.af & 0xF0) == 0x20); /* half carry only */
	assert(gb.halted);
}

static void rejects_unusable_roms(void) {
	assert(gb_emu_init(&gb, rom, 0x4000) == -1);
	assert(gb_emu_init(&gb, rom, 0xC000) == -1);
	assert(gb_emu_init(&gb, 0, sizeof(rom)) == -1);
}

static void stops_at_an_undefined_opcode(void) {
	BOOT(0, 0x00, 0xD3);
	gb_emu_run_frame(&gb, 0);
	assert(gb.fault && gb.fault_opcode == 0xD3 && gb.fault_pc == 0x0101);
}

static void notices_a_crash_into_blank_rom(void) {
	BOOT(0xFF, 0xFF);
	lcd_off();
	gb_emu_run_frame(&gb, 0);
	assert(!gb.fault);
	assert(gb.rst38_loop > 4000); /* 70224 / 16 */
	/* An ordinary RST $38 is not a crash. */
	BOOT(0, 0xFF, 0x76);
	rom[0x38] = 0xC9;
	gb_emu_run_frame(&gb, 0);
	assert(gb.rst38_loop == 0 && gb.halted && gb.sp == 0xFFFE);
}

static void relative_jumps_count_from_the_next_instruction(void) {
	static const uint8_t opcodes[] = {0x18, 0x20, 0x28, 0x30, 0x38};
	static const int offsets[] = {0, 1, 2, 127, -3, -4, -128};
	size_t op, o;
	unsigned flags;
	for (op = 0; op < sizeof(opcodes); op++)
		for (o = 0; o < sizeof(offsets) / sizeof(offsets[0]); o++)
			for (flags = 0; flags < 16; flags++) {
				uint16_t target = (uint16_t)(0x0102 + offsets[o]);
				uint8_t f = (uint8_t)(flags << 4);
				int taken = op == 0 || (op == 1 && !(f & 0x80)) || (op == 2 && (f & 0x80)) ||
					(op == 3 && !(f & 0x10)) || (op == 4 && (f & 0x10));
				/* Everything but the two legitimate destinations is a trap. */
				BOOT(0xD3, 0);
				rom[0x100] = opcodes[op];
				rom[0x101] = (uint8_t)offsets[o];
				rom[0x102] = 0x76;
				rom[target] = 0x76;
				gb.af = (uint16_t)(0x5A00 | f);
				gb_emu_run_frame(&gb, 0);
				assert(!gb.fault && gb.halted);
				assert(gb.pc == (taken ? target : 0x0102) + 1);
				assert(gb.af == (0x5A00 | f));
			}
}

static void code_can_switch_its_own_bank(void) {
	/* JP $4000. In bank 1: LD A,2; LD ($2000),A. In bank 2, at the address execution
	 * has reached by then: HALT. */
	static const uint8_t bank1[] = {0x3E, 0x02, 0xEA, 0x00, 0x20, 0xD3};
	BOOT(0, 0xC3, 0x00, 0x40);
	memcpy(rom + 0x4000, bank1, sizeof(bank1));
	rom[2 * 0x4000 + 5] = 0x76;
	gb_emu_run_frame(&gb, 0);
	assert(!gb.fault && gb.halted && gb.rom_bank == 2);
}

static void runs_oam_dma_from_hram(void) {
	/* LD A,$C0; LDH ($46),A; LD A,$28; DEC A; JR NZ,-3; RET */
	static const uint8_t dma[] = {0x3E, 0xC0, 0xE0, 0x46, 0x3E, 0x28, 0x3D, 0x20, 0xFD, 0xC9};
	BOOT(0, 0xCD, 0x80, 0xFF, 0x76);
	memcpy(gb.io + 0x80, dma, sizeof(dma));
	gb.wram[0] = 0x5A;
	gb.wram[0x9F] = 0xA5;
	gb_emu_run_frame(&gb, 0);
	assert(!gb.fault && gb.halted && gb.pc == 0x0104 && gb.sp == 0xFFFE);
	assert(gb.oam[0] == 0x5A && gb.oam[0x9F] == 0xA5);
}

/* Loops that wait for a line are skipped through. They still have to end on the very cycle
 * they would have ended on: reads happen 8 cycles into the loop and every `period` after. */
static void waiting_for_a_line_is_cycle_exact(void) {
	uint32_t line72 = 72 * GB_LINE_CYCLES, read;
	/* LDH A,(LY); CP 72; JR NZ,-6; then an undefined opcode to stop the clock. */
	BOOT(0xD3, 0xF0, 0x44, 0xFE, 72, 0x20, 0xFA, 0xD3);
	gb_emu_run_frame(&gb, 0);
	for (read = 8; read < line72; read += 32) {}
	assert(gb.fault_pc == 0x0106 && gb.now == read + 4 + 8 + 8);
	/* LD L,72; LDH A,(LY); CP L; JR NZ,-5; LDH A,(LY); CP L; JR Z,-5 */
	BOOT(0xD3, 0x2E, 72, 0xF0, 0x44, 0xBD, 0x20, 0xFB, 0xF0, 0x44, 0xBD, 0x28, 0xFB, 0xD3);
	gb_emu_run_frame(&gb, 0);
	for (read = 8 + 8; read < line72; read += 28) {}
	for (read += 4 + 4 + 8 + 8; read < line72 + GB_LINE_CYCLES; read += 28) {}
	assert(gb.fault_pc == 0x010C && gb.now == read + 4 + 4 + 8);
}

/* ---- Cartridge ---- */

static void switches_rom_banks(void) {
	/* LD A,$02; LD ($2000),A; LD A,($4000); LD ($FF80),A; HALT */
	BOOT(0, 0x3E, 0x02, 0xEA, 0x00, 0x20, 0xFA, 0x00, 0x40, 0xEA, 0x80, 0xFF, 0x76);
	rom[2 * 0x4000] = 0x5A;
	gb_emu_run_frame(&gb, 0);
	assert(hram(0) == 0x5A);
	gb_emu_write(&gb, 0x2000, 0); /* bank 0 selects bank 1 */
	assert(gb.rom_bank == 1);
}

static void tracks_changes_to_cartridge_ram(void) {
	BOOT(0, 0x76);
	gb_emu_write(&gb, 0xA000, 1); /* disabled: ignored */
	assert(gb_emu_read(&gb, 0xA000) == 0xFF && gb.sram_writes == 0);
	gb_emu_write(&gb, 0x0000, 0x0A);
	gb_emu_write(&gb, 0x4000, 2);
	gb_emu_write(&gb, 0xA085, 0x77);
	assert(gb_emu_read(&gb, 0xA085) == 0x77);
	assert(gb.sram[2 * 0x2000 + 0x85] == 0x77);
	assert(gb.sram_dirty[(2 * 0x2000 + 0x85) / GB_SRAM_SECTOR]);
	assert(gb.sram_writes == 1);
	gb_emu_write(&gb, 0xA085, 0x77); /* no change, nothing to save */
	assert(gb.sram_writes == 1);
	gb_emu_write(&gb, 0x4000, 0);
	assert(gb_emu_read(&gb, 0xA085) == 0);
	gb_emu_write(&gb, 0x0000, 0);
	assert(gb_emu_read(&gb, 0xA085) == 0xFF);
}

/* ---- Timers and interrupts ---- */

static void keeps_going_while_the_lcd_is_off(void) {
	/* XOR A; LDH ($40),A; LD A,$5A; LDH ($80),A; HALT */
	BOOT(0, 0xAF, 0xE0, 0x40, 0x3E, 0x5A, 0xE0, 0x80, 0x76);
	gb_emu_run_frame(&gb, 0);
	assert(hram(0) == 0x5A);
	assert(gb_emu_read(&gb, 0xFF44) == 0);
	assert(gb_emu_shade(&gb, 80, 72) == 0);
}

static void frames_last_one_vblank_period(void) {
	uint32_t t;
	BOOT(0, 0x18, 0xFE); /* JR -2 */
	gb_emu_run_frame(&gb, 0);
	assert(gb_emu_read(&gb, 0xFF44) == 144);
	t = gb.now;
	gb_emu_run_frame(&gb, 0);
	assert(gb_emu_read(&gb, 0xFF44) == 144);
	assert(gb.now - t > GB_FRAME_CYCLES - 24 && gb.now - t < GB_FRAME_CYCLES + 24);
}

static void timer_wakes_halt_after_ei(void) {
	/* DI; TIMA=$FE; TMA=0; TAC=enabled, 16 cycles; IE=timer; EI; HALT */
	BOOT(0, 0xF3, 0x3E, 0xFE, 0xE0, 0x05, 0xAF, 0xE0, 0x06, 0x3E, 0x05, 0xE0, 0x07,
		0x3E, 0x04, 0xE0, 0xFF, 0xFB, 0x76);
	/* Handler: XOR A; LDH ($07),A; LD A,$A5; LDH ($80),A; HALT */
	memcpy(rom + 0x50, (const uint8_t[]){0xAF, 0xE0, 0x07, 0x3E, 0xA5, 0xE0, 0x80, 0x76}, 8);
	gb_emu_run_frame(&gb, 0);
	assert(hram(0) == 0xA5);
	assert(gb.halted && !gb.ime);
}

static void ei_takes_effect_one_instruction_late(void) {
	/* An interrupt is already waiting. EI; INC B; then the handler must see B = 1. */
	BOOT(0, 0x06, 0x00, 0x3E, 0x01, 0xE0, 0xFF, 0xE0, 0x0F, 0xFB, 0x04, 0x04, 0x04, 0x76);
	memcpy(rom + 0x40, (const uint8_t[]){0x78, 0xE0, 0x80, 0x76}, 4); /* LD A,B; LDH ($80),A */
	gb_emu_run_frame(&gb, 0);
	assert(hram(0) == 1);
	/* EI; DI never lets one in. */
	BOOT(0, 0x3E, 0x01, 0xE0, 0xFF, 0xE0, 0x0F, 0xFB, 0xF3, 0x3E, 0x77, 0xE0, 0x80, 0x18, 0xFE);
	memcpy(rom + 0x40, (const uint8_t[]){0xD3}, 1);
	gb_emu_run_frame(&gb, 0);
	assert(!gb.fault && hram(0) == 0x77);
}

static void stat_wakes_halt_at_hblank(void) {
	/* STAT = mode 0 interrupt; IF = 0; IE = STAT; HALT (IME off); then disable IE,
	 * record LY, HALT. */
	BOOT(0, 0x3E, 0x08, 0xE0, 0x41, 0xAF, 0xE0, 0x0F, 0x3E, 0x02, 0xE0, 0xFF, 0x76,
		0xAF, 0xE0, 0xFF, 0xF0, 0x41, 0xE0, 0x80, 0x3E, 0x5A, 0xE0, 0x81, 0x76);
	gb_emu_run_frame(&gb, 0);
	assert(hram(1) == 0x5A);
	assert((hram(0) & 3) == 0); /* in HBlank when it woke */
}

static void lyc_interrupts_on_its_line(void) {
	/* LYC=100, STAT=LYC, IE=STAT, IF=0, EI, loop. Handler records LY. */
	BOOT(0, 0x3E, 0x64, 0xE0, 0x45, 0x3E, 0x40, 0xE0, 0x41, 0x3E, 0x02, 0xE0, 0xFF,
		0xAF, 0xE0, 0x0F, 0xFB, 0x18, 0xFE);
	memcpy(rom + 0x48, (const uint8_t[]){0xF0, 0x44, 0xE0, 0x80, 0x21, 0x81, 0xFF, 0x34, 0xD9}, 9);
	gb_emu_run_frame(&gb, 0);
	gb_emu_run_frame(&gb, 0);
	gb_emu_run_frame(&gb, 0);
	assert(hram(0) == 100);
	assert(hram(1) == 3); /* once per frame */
}

static void fast_timer_reloads_exactly(void) {
	int before, after;
	BOOT(0, 0x76);
	lcd_off();
	gb_emu_write(&gb, 0xFF04, 0);
	gb_emu_write(&gb, 0xFF05, 0xFE);
	gb_emu_write(&gb, 0xFF06, 0xA0);
	gb_emu_write(&gb, 0xFF0F, 0);
	gb_emu_write(&gb, 0xFF07, 0x05); /* 16-cycle period */
	before = 0xFE;
	gb_emu_run_frame(&gb, 0);
	after = gb_emu_read(&gb, 0xFF05);
	/* 4389 increments: 2 to the first overflow, then a cycle of 96. */
	assert(before + 2 == 256 && after == 0xA0 + (4389 - 2) % 96);
	assert(gb_emu_read(&gb, 0xFF0F) & 4);
}

static void unplugged_serial_transfers_finish(void) {
	/* Games wait for this with a timeout at best. SB=$12; SC=$81; HALT. */
	BOOT(0, 0x3E, 0x12, 0xE0, 0x01, 0x3E, 0x81, 0xE0, 0x02, 0x76);
	gb_emu_run_frame(&gb, 0);
	assert(gb_emu_read(&gb, 0xFF01) == 0xFF);
	assert(!(gb_emu_read(&gb, 0xFF02) & 0x80));
	assert(gb_emu_read(&gb, 0xFF0F) & 8);
}

static void reads_the_joypad(void) {
	BOOT(0, 0x76);
	gb_emu_run_frame(&gb, GB_BTN_A | GB_BTN_LEFT);
	gb_emu_write(&gb, 0xFF00, 0x20);
	assert((gb_emu_read(&gb, 0xFF00) & 0x0F) == 0x0D); /* LEFT low */
	gb_emu_write(&gb, 0xFF00, 0x10);
	assert((gb_emu_read(&gb, 0xFF00) & 0x0F) == 0x0E); /* A low */
	gb_emu_write(&gb, 0xFF00, 0x30);
	assert((gb_emu_read(&gb, 0xFF00) & 0x0F) == 0x0F);
}

/* ---- Picture ---- */

static void solid_tile(int tile, int color) {
	int row;
	for (row = 0; row < 8; row++) {
		gb_emu_write(&gb, (uint16_t)(0x8000 + tile * 16 + row * 2), (color & 1) ? 0xFF : 0);
		gb_emu_write(&gb, (uint16_t)(0x8001 + tile * 16 + row * 2), (color & 2) ? 0xFF : 0);
	}
}

static void fill_map(uint16_t addr, uint8_t tile) {
	int i;
	for (i = 0; i < 0x400; i++) gb_emu_write(&gb, (uint16_t)(addr + i), tile);
}

static void draws_scrolled_background_and_window(void) {
	int row, x;
	BOOT(0, 0x76);
	/* Tile 1 repeats colours 0,1,2,3; tile 2 is solid colour 2. */
	for (row = 0; row < 8; row++) {
		gb_emu_write(&gb, (uint16_t)(0x8010 + row * 2), 0x55);
		gb_emu_write(&gb, (uint16_t)(0x8011 + row * 2), 0x33);
	}
	solid_tile(2, 2);
	fill_map(0x9800, 1);
	fill_map(0x9C00, 2);
	gb_emu_write(&gb, 0xFF47, 0xE4);
	gb_emu_write(&gb, 0xFF43, 3);
	gb_emu_write(&gb, 0xFF4A, 10);
	gb_emu_write(&gb, 0xFF4B, 12); /* window from screen x = 5 */
	gb_emu_write(&gb, 0xFF40, 0xF1);
	gb_emu_run_frame(&gb, 0);
	for (x = 0; x < GB_SCREEN_W; x++) {
		assert(gb_emu_shade(&gb, x, 9) == ((x + 3) & 3));
		assert(gb_emu_shade(&gb, x, 10) == (x < 5 ? ((x + 3) & 3) : 2));
	}
	/* Window partly off the left edge. */
	gb_emu_write(&gb, 0xFF4B, 3);
	gb_emu_run_frame(&gb, 0);
	for (x = 0; x < GB_SCREEN_W; x++) assert(gb_emu_shade(&gb, x, 10) == 2);
}

static void put_sprite(int n, int x, int y, int tile, int flags) {
	gb_emu_write(&gb, (uint16_t)(0xFE00 + n * 4), (uint8_t)(y + 16));
	gb_emu_write(&gb, (uint16_t)(0xFE01 + n * 4), (uint8_t)(x + 8));
	gb_emu_write(&gb, (uint16_t)(0xFE02 + n * 4), (uint8_t)tile);
	gb_emu_write(&gb, (uint16_t)(0xFE03 + n * 4), (uint8_t)flags);
}

static void draws_sprites_with_dmg_priority(void) {
	int i;
	BOOT(0, 0x76);
	solid_tile(0, 1);
	solid_tile(1, 2);
	solid_tile(2, 3);
	fill_map(0x9800, 0);
	gb_emu_write(&gb, 0xFF47, 0xE4);
	gb_emu_write(&gb, 0xFF48, 0xE4);
	gb_emu_write(&gb, 0xFF49, 0x00);
	gb_emu_write(&gb, 0xFF40, 0x93);
	put_sprite(0, 30, 0, 1, 0);
	put_sprite(1, 26, 0, 2, 0);    /* smaller x wins the overlap */
	put_sprite(2, 40, 0, 2, 0x80); /* behind a non-zero background */
	put_sprite(3, 50, 0, 2, 0x10); /* OBP1: all white */
	put_sprite(4, -4, 0, 2, 0);    /* half off the left edge */
	put_sprite(5, 156, 0, 2, 0);   /* and the right */
	gb_emu_run_frame(&gb, 0);
	assert(gb_emu_shade(&gb, 30, 0) == 3);
	assert(gb_emu_shade(&gb, 35, 0) == 2);
	assert(gb_emu_shade(&gb, 40, 0) == 1);
	assert(gb_emu_shade(&gb, 50, 0) == 0);
	assert(gb_emu_shade(&gb, 3, 0) == 3 && gb_emu_shade(&gb, 4, 0) == 1);
	assert(gb_emu_shade(&gb, 155, 0) == 1 && gb_emu_shade(&gb, 159, 0) == 3);
	assert(gb_emu_shade(&gb, 30, 8) == 1);
	gb_emu_write(&gb, 0xFF40, 0x91);
	gb_emu_run_frame(&gb, 0);
	assert(gb_emu_shade(&gb, 30, 0) == 1);
	/* Only the first ten sprites on a line are shown. */
	gb_emu_write(&gb, 0xFF40, 0x93);
	for (i = 0; i < 12; i++) put_sprite(i, i * 12, 40, 2, 0);
	gb_emu_run_frame(&gb, 0);
	assert(gb_emu_shade(&gb, 9 * 12, 40) == 3);
	assert(gb_emu_shade(&gb, 10 * 12, 40) == 1);
}

/* Scrolling part of the screen by changing registers while it is being drawn. */
static void register_changes_split_the_screen(void) {
	/* Wait for LY = 72, set SCX = 8, wait for LY = 145, set SCX = 0, repeat. */
	int frame;
	BOOT(0, 0xF0, 0x44, 0xFE, 0x48, 0x20, 0xFA, 0x3E, 0x08, 0xE0, 0x43,
		0xF0, 0x44, 0xFE, 0x91, 0x20, 0xFA, 0xAF, 0xE0, 0x43, 0x18, 0xEB);
	solid_tile(1, 3);
	fill_map(0x9800, 0);
	{
		int row;
		for (row = 0; row < 32; row++) gb_emu_write(&gb, (uint16_t)(0x9800 + row * 32 + 1), 1);
	}
	gb_emu_write(&gb, 0xFF47, 0xE4);
	for (frame = 0; frame < 4; frame++) {
		gb_emu_run_frame(&gb, 0);
		if (!frame) continue;
		assert(gb_emu_shade(&gb, 8, 10) == 3 && gb_emu_shade(&gb, 0, 10) == 0);
		assert(gb_emu_shade(&gb, 8, 71) == 3);
		assert(gb_emu_shade(&gb, 0, 74) == 3 && gb_emu_shade(&gb, 8, 74) == 0);
		assert(gb_emu_shade(&gb, 0, 143) == 3);
	}
}

static void skipped_frames_are_drawn_later(void) {
	uint32_t serial;
	BOOT(0, 0x76);
	gb_emu_run_frame(&gb, 0);
	serial = gb.picture_serial;
	gb_emu_run_frame(&gb, 0);
	assert(gb.picture_serial == serial); /* nothing changed, nothing drawn */
	gb_emu_write(&gb, 0xFF47, 0xFF);
	gb.skip_render = 1;
	gb_emu_run_frame(&gb, 0);
	assert(gb.picture_serial == serial && gb_emu_shade(&gb, 0, 0) == 0);
	gb.skip_render = 0;
	gb_emu_run_frame(&gb, 0);
	assert(gb.picture_serial != serial && gb_emu_shade(&gb, 0, 0) == 3);
}

/* ---- Sound registers ---- */

static void tracks_sound_channels(void) {
	int i;
	BOOT(0, 0x76);
	gb_emu_write(&gb, 0xFF12, 0xF1); /* volume 15, fading one step per 1/64 s */
	gb_emu_write(&gb, 0xFF13, 0x34);
	gb_emu_write(&gb, 0xFF14, 0x85);
	assert(gb.apu.ch[0].on && gb.apu.ch[0].volume == 15 && gb.apu.ch[0].freq == 0x534);
	assert(gb_emu_read(&gb, 0xFF26) == 0xF1);
	for (i = 0; i < 10; i++) gb_emu_run_frame(&gb, 0);
	assert(gb.apu.ch[0].volume >= 3 && gb.apu.ch[0].volume <= 7);
	/* Length counter: 64 - 60 = 4 steps of 1/256 s. */
	gb_emu_write(&gb, 0xFF16, 60);
	gb_emu_write(&gb, 0xFF17, 0xF0);
	gb_emu_write(&gb, 0xFF19, 0xC0);
	assert(gb.apu.ch[1].on);
	gb_emu_run_frame(&gb, 0);
	gb_emu_run_frame(&gb, 0);
	assert(!gb.apu.ch[1].on);
	/* A channel with its DAC off does not sound. */
	gb_emu_write(&gb, 0xFF17, 0);
	gb_emu_write(&gb, 0xFF19, 0x80);
	assert(!gb.apu.ch[1].on);
	/* Upward sweep past 2047 cuts the channel. */
	gb_emu_write(&gb, 0xFF10, 0x11);
	gb_emu_write(&gb, 0xFF14, 0x85);
	assert(gb.apu.ch[0].on);
	for (i = 0; i < 6; i++) gb_emu_run_frame(&gb, 0);
	assert(!gb.apu.ch[0].on);
	/* Master off clears everything. */
	gb_emu_write(&gb, 0xFF26, 0);
	assert(gb_emu_read(&gb, 0xFF26) == 0x70 && gb.io[0x12] == 0);
}

int main(void) {
	runs_a_basic_program();
	rejects_unusable_roms();
	stops_at_an_undefined_opcode();
	notices_a_crash_into_blank_rom();
	relative_jumps_count_from_the_next_instruction();
	code_can_switch_its_own_bank();
	runs_oam_dma_from_hram();
	waiting_for_a_line_is_cycle_exact();
	switches_rom_banks();
	tracks_changes_to_cartridge_ram();
	keeps_going_while_the_lcd_is_off();
	frames_last_one_vblank_period();
	timer_wakes_halt_after_ei();
	ei_takes_effect_one_instruction_late();
	stat_wakes_halt_at_hblank();
	lyc_interrupts_on_its_line();
	fast_timer_reloads_exactly();
	unplugged_serial_transfers_finish();
	reads_the_joypad();
	draws_scrolled_background_and_window();
	draws_sprites_with_dmg_priority();
	register_changes_split_the_screen();
	skipped_frames_are_drawn_later();
	tracks_sound_channels();
	puts("gb_emu tests passed");
	return 0;
}
