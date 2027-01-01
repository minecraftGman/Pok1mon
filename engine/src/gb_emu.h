/* DMG Game Boy runtime used by the PS1 engine. It executes the ROM supplied by the
 * user at runtime; no game data is compiled into the engine.
 *
 * Pure C with no PS1 dependencies, so everything here is unit-tested on the host. */
#ifndef GB_EMU_H
#define GB_EMU_H

#include <stddef.h>
#include <stdint.h>

#include "gb_apu.h"

#define GB_SCREEN_W 160
#define GB_SCREEN_H 144
#define GB_ROW_WORDS (GB_SCREEN_W / 8) /* 4 bits per pixel, 8 pixels per word */

#define GB_FRAME_CYCLES 70224
#define GB_LINE_CYCLES  456

#define GB_SRAM_SIZE   0x8000u /* 4 x 8 KiB MBC3 RAM banks */
#define GB_SRAM_SECTOR 128u    /* granularity of sram_dirty; matches a memory card frame */

/* Buttons use the DMG joypad layout. */
enum {
	GB_BTN_RIGHT  = 0x01,
	GB_BTN_LEFT   = 0x02,
	GB_BTN_UP     = 0x04,
	GB_BTN_DOWN   = 0x08,
	GB_BTN_A      = 0x10,
	GB_BTN_B      = 0x20,
	GB_BTN_SELECT = 0x40,
	GB_BTN_START  = 0x80
};

/* Scheduled hardware events, as absolute times in CPU cycles (4.194304 MHz). */
enum { GB_EV_PPU, GB_EV_TIMER, GB_EV_APU, GB_EV_SERIAL, GB_EV_FRAME, GB_EV_COUNT };

typedef struct {
	/* CPU registers. Only current while gb_emu_run_frame() is not running. */
	uint16_t af, bc, de, hl, sp, pc;
	uint8_t  ime, ei_pending, halted;

	/* Set when an undefined opcode is executed; emulation stops there. */
	uint8_t  fault, fault_opcode, fault_bank;
	uint16_t fault_pc;
	/* RST $38s executed at $0038 itself during the last frame. Thousands of them are
	 * the signature of a crash into blank ROM. */
	uint16_t rst38_loop;

	/* Time. While the CPU runs, now == target - cyc. */
	uint32_t now;
	uint32_t ev[GB_EV_COUNT];

	/* Mapper */
	uint8_t  rom_bank, ram_bank, ram_enabled, rom_bank_mask;

	/* Timers */
	uint32_t div_base;  /* time at which the internal divider was zero */
	uint32_t tima_time; /* time at which io[TIMA] was last exact */

	/* LCD */
	uint32_t line_start;  /* start time of line `ly` */
	uint8_t  ly, stat_line;
	uint8_t  window_line; /* the DMG's internal window row counter */
	uint8_t  render_line; /* first line of this frame not drawn yet */
	uint8_t  dirty, dirty_next; /* does the picture differ from `fb`? */
	uint8_t  sprites_dirty;
	uint8_t  frame_done;

	uint8_t  buttons;

	/* Set by the frontend: emulate the next frame without drawing it. */
	uint8_t  skip_render;
	/* Incremented whenever fb or line_palette changes. */
	uint32_t picture_serial;

	/* $FF00-$FFFF: I/O registers, HRAM and IE in one page. */
	uint8_t  io[0x100] __attribute__((aligned(4)));
	uint8_t  oam[0xA0] __attribute__((aligned(4)));

	GbApu    apu;

	const uint8_t *rom;
	size_t   rom_size;

	/* The picture: 4bpp, leftmost pixel in the low nibble (the PS1's own texture
	 * layout). 0-3 are background colours, 5-7 OBP0 and 9-11 OBP1 colours. */
	uint32_t fb[GB_SCREEN_H][GB_ROW_WORDS];
	/* Per line: BGP | OBP0 << 8 | OBP1 << 16. */
	uint32_t line_palette[GB_SCREEN_H];

	/* Tile data decoded to 4bpp rows, kept in step with vram. */
	uint32_t tiles[384][8];
	uint8_t  line_sprites[GB_SCREEN_H][10];
	uint8_t  line_sprite_count[GB_SCREEN_H];

	uint8_t  vram[0x2000] __attribute__((aligned(4)));
	uint8_t  wram[0x2000] __attribute__((aligned(4)));
	uint8_t  sram[GB_SRAM_SIZE] __attribute__((aligned(4)));
	uint8_t  sram_dirty[GB_SRAM_SIZE / GB_SRAM_SECTOR];
	uint32_t sram_writes; /* incremented on every write that changes sram */
	/* If set, called when the game is about to access RAM bank 1-3, where Red and Blue
	 * keep their saves. Lets the frontend fill sram in the background until then. */
	void   (*before_sram)(void);
} GbEmu;

/* Initialises the machine to the state the boot ROM leaves behind. `sram` survives if
 * the caller fills it afterwards. Returns 0, or -1 if the ROM cannot be executed. */
int gb_emu_init(GbEmu *gb, const uint8_t *rom, size_t rom_size);

/* Runs until the next VBlank, or for one frame's worth of cycles while the LCD is off. */
void gb_emu_run_frame(GbEmu *gb, uint8_t buttons);

/* Bus access outside the CPU loop, for tests and diagnostics. */
uint8_t gb_emu_read(GbEmu *gb, uint16_t addr);
void    gb_emu_write(GbEmu *gb, uint16_t addr, uint8_t value);

/* Shade 0 (white) to 3 (black) of a pixel of the current picture. */
int gb_emu_shade(const GbEmu *gb, int x, int y);

#endif
