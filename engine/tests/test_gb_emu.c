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
	assert(gb.rst38_source_pc == 0x0100);
	assert(gb.rst38_return_pc == 0x0101);
	assert(gb.rst38_count == 1);
	assert(gb.last_pc == 0x0038);
	assert(gb.last_opcode == 0x76);
	assert(gb.sp == 0xFFFC);
}

int main(void) {
	run_basic_program();
	switches_mbc3_rom_banks();
	progresses_when_lcd_is_disabled();
	records_unsupported_opcode();
	traces_rst38_origin();
	return 0;
}
