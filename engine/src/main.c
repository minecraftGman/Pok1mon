/*
 * Pokemon Red/Blue for PlayStation - PS1 frontend for the DMG runtime.
 *
 * The disc built by pkmn-ps1-builder contains the user's own ROM as \GAME.GB.
 * This program loads and validates it, runs the Game Boy core, and presents its
 * framebuffer on the PS1. No game data is compiled into the executable.
 */

#include <stdint.h>
#include <psxgpu.h>
#include <psxpad.h>

#include "disc_read.h"
#include "gb_emu.h"
#include "gb_header.h"

#define SCREEN_W 320
#define SCREEN_H 240
#define OT_LEN   8
#define BUF_LEN  4096
/* Double-buffered display occupies x=0..319. Keep the 160x144 16-bit Game
 * Boy texture beside it in otherwise unused VRAM. */
#define GB_TEX_X 320
#define GB_TEX_Y 0

/* Standard digital-pad bit layout in the two-byte buffer managed by libpad.
 * The PS1 sends these bits active-low. */
#define PAD_SELECT 0x0001
#define PAD_START  0x0008
#define PAD_UP     0x0010
#define PAD_RIGHT  0x0020
#define PAD_DOWN   0x0040
#define PAD_LEFT   0x0080
#define PAD_TRI    0x1000
#define PAD_CIR    0x2000
#define PAD_CROSS  0x4000
#define PAD_SQR    0x8000
#define PAD_BUF_SIZE 34

/* InitPAD/StartPAD fill these asynchronously through the BIOS. Two aligned
 * buffers support both controller ports, although gameplay reads port 1 only. */
static uint8_t pad_buffers[2][PAD_BUF_SIZE] __attribute__((aligned(4)));

typedef struct {
	DISPENV  disp;
	DRAWENV  draw;
	uint32_t ot[OT_LEN];
	uint8_t  prims[BUF_LEN];
} Frame;

typedef struct {
	Frame    frames[2];
	int      cur;
	uint8_t *next;
} Screen;

static Screen screen;

/* 1 MiB ROM plus one spare sector, kept in .bss (PS1 has 2 MiB of RAM). */
#define ROM_BUF_SIZE (GB_ROM_SIZE + 2048u)
static uint8_t rom_buf[ROM_BUF_SIZE] __attribute__((aligned(4)));
/* GbEmu contains cartridge RAM plus a 160x144 framebuffer (about 95 KiB).
 * Keep it in BSS rather than on the PS-X EXE's small C stack: stack overflow
 * can quietly corrupt the front-end state while leaving only a white texture. */
static GbEmu game __attribute__((aligned(4)));

static void screen_init(int r, int g, int b) {
	for (int i = 0; i < 2; i++) {
		Frame *f = &screen.frames[i];
		SetDefDrawEnv(&f->draw, 0, i * SCREEN_H, SCREEN_W, SCREEN_H);
		SetDefDispEnv(&f->disp, 0, i * SCREEN_H, SCREEN_W, SCREEN_H);
		setRGB0(&f->draw, r, g, b);
		f->draw.isbg = 1;
	}
	screen.cur  = 0;
	screen.next = screen.frames[0].prims;
	ClearOTagR(screen.frames[0].ot, OT_LEN);
	SetDispMask(1);
}

static void screen_set_bg(int r, int g, int b) {
	for (int i = 0; i < 2; i++)
		setRGB0(&screen.frames[i].draw, r, g, b);
}

static void text(int x, int y, const char *s) {
	Frame *f    = &screen.frames[screen.cur];
	screen.next = (uint8_t *) FntSort(&f->ot[0], screen.next, x, y, s);
}

static void screen_flip(void) {
	DrawSync(0);
	VSync(0);

	Frame *draw = &screen.frames[screen.cur];
	Frame *disp = &screen.frames[screen.cur ^ 1];

	PutDispEnv(&disp->disp);
	DrawOTagEnv(&draw->ot[OT_LEN - 1], &draw->draw);

	screen.cur ^= 1;
	screen.next = disp->prims;
	ClearOTagR(disp->ot, OT_LEN);
}

/* Upload one Game Boy frame and present it scaled from 160x144 to the PS1's
 * 320x240 display. The whole source image is a single 16-bit texture, so
 * gameplay costs one GPU primitive per frame rather than one per pixel. */
static void screen_game(const uint16_t *pixels) {
	RECT texture = { GB_TEX_X, GB_TEX_Y, GB_SCREEN_W, GB_SCREEN_H };
	Frame *f = &screen.frames[screen.cur];
	/* A textured quad carries its own texture-page field. SPRT primitives do
	 * not, which would otherwise leave the display using the font's page. */
	POLY_FT4 *quad = (POLY_FT4 *)screen.next;

	LoadImage(&texture, (uint32_t *)pixels);
	setPolyFT4(quad);
	setRGB0(quad, 128, 128, 128);
	setXY4(quad, 0, 0, SCREEN_W, 0, 0, SCREEN_H, SCREEN_W, SCREEN_H);
	setUV4(quad, 0, 0, GB_SCREEN_W - 1, 0,
	       0, GB_SCREEN_H - 1, GB_SCREEN_W - 1, GB_SCREEN_H - 1);
	setTPage(quad, 2, 0, GB_TEX_X, GB_TEX_Y);
	addPrim(&f->ot[0], quad);
	screen.next += sizeof(*quad);
	screen_flip();
}

static void pads_init(void) {
	int i;
	/* Until the first successful BIOS poll, make the buffers represent a pad
	 * with every button released rather than accidentally starting the game. */
	for (i = 0; i < PAD_BUF_SIZE * 2; i++)
		((uint8_t *)pad_buffers)[i] = 0xFF;
	InitPAD(pad_buffers[0], PAD_BUF_SIZE, pad_buffers[1], PAD_BUF_SIZE);
	StartPAD();
	ChangeClearPAD(0);
}

static uint16_t read_pad0(void) {
	/* A nonzero status byte means the controller is not presently usable.
	 * Treat it as no buttons held. The two button bytes are low byte then high
	 * byte on the target's little-endian CPU. */
	if (pad_buffers[0][0] != 0)
		return 0xFFFF;
	return (uint16_t)(pad_buffers[0][2] | ((uint16_t)pad_buffers[0][3] << 8));
}

static uint8_t game_buttons(uint16_t pad) {
	/* libpad uses active-low bits: a cleared bit represents a pressed button.
	 * Convert that representation before mapping it to Game Boy input. */
	uint16_t pressed = (uint16_t)~pad;
	uint8_t out = 0;
	if (pressed & PAD_RIGHT)  out |= GB_BTN_RIGHT;
	if (pressed & PAD_LEFT)   out |= GB_BTN_LEFT;
	if (pressed & PAD_UP)     out |= GB_BTN_UP;
	if (pressed & PAD_DOWN)   out |= GB_BTN_DOWN;
	/* Cross is A and Circle is B; Square/Triangle duplicate them for common
	 * controller layouts. */
	if (pressed & (PAD_CROSS | PAD_SQR)) out |= GB_BTN_A;
	if (pressed & (PAD_CIR | PAD_TRI))   out |= GB_BTN_B;
	if (pressed & PAD_SELECT) out |= GB_BTN_SELECT;
	if (pressed & PAD_START)  out |= GB_BTN_START;
	return out;
}

/* Draws the current text once on both buffers so it is visible immediately. */
static void show(const char *l1, const char *l2, const char *l3, const char *l4) {
	for (int i = 0; i < 2; i++) {
		text(16, 24, l1);
		text(16, 48, l2);
		text(16, 72, l3);
		text(16, 96, l4);
		screen_flip();
	}
}

static void hex_at(char *out, int offset, uint16_t value, int digits) {
	static const char digits_hex[] = "0123456789ABCDEF";
	int i;
	for (i = digits - 1; i >= 0; i--) {
		out[offset + i] = digits_hex[value & 0x0F];
		value >>= 4;
	}
}

/* A textured white screen proves that the PS1 quad path is working, but it
 * cannot distinguish an intentionally blank Game Boy frame from a CPU/video
 * startup failure.  Turn a prolonged blank into an on-console report with
 * enough state to trace the next fault rather than leaving a silent white
 * screen indefinitely. */
static void report_blank_game_boy_video(const GbEmu *game) {
	char cpu[] = "PC 0000 PREV 0000 OP 00";
	char entry[] = "ENTRY 0000 OP 00 RST 0000";
	char rst_state[] = "TO 0000 N 0000 SP 0000";
	/* The latest RST $38 event becomes $0038 -> $0039 in a recursive vector.
	 * Show both the predecessor that first entered $0038 and the immutable
	 * first RST event, so bad jumps/returns and explicit RSTs are distinguishable. */
	hex_at(cpu, 3, game->pc, 4);
	hex_at(cpu, 13, game->last_pc, 4);
	hex_at(cpu, 21, game->last_opcode, 2);
	hex_at(entry, 6, game->vector38_entry_prev_pc, 4);
	hex_at(entry, 14, game->vector38_entry_prev_opcode, 2);
	hex_at(entry, 21, game->rst38_first_source_pc, 4);
	hex_at(rst_state, 3, game->rst38_first_return_pc, 4);
	hex_at(rst_state, 10, game->rst38_count, 4);
	hex_at(rst_state, 18, game->sp, 4);
	screen_set_bg(96, 0, 96);
	/* Rebuild the text every display cycle. A one-time text submission would
	 * alternate with the cleared half of the double buffer and be hard to read. */
	for (;;)
		show("Game Boy startup stayed blank", cpu, entry, rst_state);
}

static void report_game_boy_fault(const GbEmu *game) {
	char fault[] = "OPCODE 00 AT PC 0000";
	hex_at(fault, 7, game->fault_opcode, 2);
	hex_at(fault, 16, game->fault_pc, 4);
	screen_set_bg(96, 48, 0);
	/* See the double-buffer note in report_blank_game_boy_video(). */
	for (;;)
		show("Game Boy CPU fault", fault, "Please capture this screen", "for the emulator trace");
}

static int pixels_are_white(const uint16_t *pixels) {
	int i;
	for (i = 0; i < GB_SCREEN_W * GB_SCREEN_H; i++)
		if (pixels[i] != 0x7FFF)
			return 0;
	return 1;
}

static void hang(void) {
	for (;;)
		screen_flip();
}

int main(int argc, const char **argv) {
	ResetGraph(0);
	FntLoad(960, 0);
	screen_init(32, 32, 32);

	show("Pokemon PS1 engine", "Loading GAME.GB...", "", "");

	int err = disc_init();
	size_t size = 0;
	if (err == DISC_OK)
		err = disc_read_file("\\GAME.GB;1", rom_buf, ROM_BUF_SIZE, &size);
	if (err != DISC_OK) {
		screen_set_bg(96, 0, 96);
		show("Could not load ROM", disc_error_text(err), "", "");
		hang();
	}

	GbHeader h;
	gb_header_parse(rom_buf, size, &h);

	if (!gb_header_is_supported(&h)) {
		screen_set_bg(96, 64, 0);
		show("Unsupported ROM", h.title[0] ? h.title : "(no title)",
		     h.size_ok ? "size ok" : "bad size",
		     h.header_ok ? "header ok" : "bad header checksum");
		hang();
	}

	if (h.version == GB_VERSION_RED)
		screen_set_bg(120, 0, 0);
	else
		screen_set_bg(0, 0, 120);

	const char *banks = (h.rom_banks == 64) ? "64 banks" : "unexpected bank count";
	show(gb_version_name(h.version), "ROM loaded from disc", banks, "Starting game...");

	if (gb_emu_init(&game, rom_buf, size) != 0) {
		screen_set_bg(96, 0, 96);
		show("Could not start Game Boy runtime", "ROM initialisation failed", "", "");
		hang();
	}

	/* The controller is sampled once per fixed Game Boy frame budget.  This
	 * intentionally keeps startup progressing when the ROM temporarily disables
	 * the Game Boy LCD, while screen_game's VSync supplies PS1 display pacing. */
	pads_init();
	screen_set_bg(0, 0, 0);
	int blank_frames = 0;
	for (;;) {
		uint16_t pad = read_pad0();
		const uint16_t *pixels = gb_emu_run_frame(&game, game_buttons(pad));
		if (game.fault)
			report_game_boy_fault(&game);
		/* Pokémon should have produced non-white startup video well before
		 * one emulated second has elapsed. Surface core state instead of
		 * displaying an unexplained white texture forever. */
		if (pixels_are_white(pixels)) {
			if (++blank_frames >= 60)
				report_blank_game_boy_video(&game);
		} else {
			blank_frames = 0;
		}
		screen_game(pixels);
	}
	return 0;
}
