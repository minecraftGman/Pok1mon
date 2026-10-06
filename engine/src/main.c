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
/* Preserve the DMG's 10:9 aspect ratio with an overscan-safe border. */
#define GAME_W 240
#define GAME_H 216
#define GAME_X ((SCREEN_W - GAME_W) / 2)
#define GAME_Y ((SCREEN_H - GAME_H) / 2)
#define OT_LEN   8
#define BUF_LEN  16384 /* Room for the eight-row frozen CPU trace and font primitives. */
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

/* Minimum number of display refreshes between presented frames: 1 for menus,
 * 2 (a locked 30 Hz) while the game runs.  The flip always lands on a vblank, so
 * the picture never tears, and a frame that fits in the budget is held until the
 * boundary rather than shown early. */
static int pace_vblanks = 1;
static int last_flip_vb;

static void screen_flip(void) {
	DrawSync(0);
	{
		/* Present only on a vblank edge, at least pace_vblanks after the last
		 * flip.  VSync(-1) is the SDK's vblank counter; it only changes inside the
		 * vblank interrupt, so waiting for it to reach a target lands exactly on an
		 * edge.  If the frame is already late, wait for the next edge rather than
		 * switching buffers mid-scan, which shows up as horizontal tearing. */
		int target = last_flip_vb + pace_vblanks;
		int now = VSync(-1);
		if (now >= target)
			target = now + 1;
		while (VSync(-1) < target)
			;
		last_flip_vb = VSync(-1);
	}

	Frame *draw = &screen.frames[screen.cur];
	Frame *disp = &screen.frames[screen.cur ^ 1];

	PutDispEnv(&disp->disp);
	DrawOTagEnv(&draw->ot[OT_LEN - 1], &draw->draw);

	screen.cur ^= 1;
	screen.next = disp->prims;
	ClearOTagR(disp->ot, OT_LEN);
}

/* Upload one Game Boy frame and present it at 240x216 inside the PS1's
 * 320x240 display, rather than stretching it across the entire output. The whole source image is a single 16-bit texture, so
 * gameplay costs one GPU primitive per frame rather than one per pixel. */
static void screen_game(const uint16_t *pixels, int upload) {
	RECT texture = { GB_TEX_X, GB_TEX_Y, GB_SCREEN_W, GB_SCREEN_H };
	Frame *f = &screen.frames[screen.cur];
	/* A textured quad carries its own texture-page field. SPRT primitives do
	 * not, which would otherwise leave the display using the font's page. */
	POLY_FT4 *quad = (POLY_FT4 *)screen.next;

	/* The texture lives in its own VRAM area, so an unchanged Game Boy frame
	 * (idle text box, waiting on input) needs no 46 KiB re-upload. */
	if (upload) {
		/* The previous frame's quad is still being drawn from this texture until
		 * the GPU goes idle; overwriting it now would mix two Game Boy frames in
		 * the picture that is about to be displayed. */
		DrawSync(0);
		LoadImage(&texture, (uint32_t *)pixels);
	}
	setPolyFT4(quad);
	setRGB0(quad, 128, 128, 128);
	setXY4(quad, GAME_X, GAME_Y, GAME_X + GAME_W, GAME_Y,
	       GAME_X, GAME_Y + GAME_H, GAME_X + GAME_W, GAME_Y + GAME_H);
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

static void dec_at(char *out, int offset, uint32_t value, int digits) {
	int i;
	for (i = digits - 1; i >= 0; i--) {
		out[offset + i] = (char)('0' + value % 10u);
		value /= 10u;
	}
}

/* A textured white screen proves that the PS1 quad path is working, but it
 * cannot distinguish an intentionally blank Game Boy frame from a CPU/video
 * startup failure.  Turn a prolonged blank into an on-console report with
 * enough state to trace the next fault rather than leaving a silent white
 * screen indefinitely. */
static void report_blank_game_boy_video(const GbEmu *game) {
	char cpu[] = "PC 0000 PREV 0000 OP 00";
	/* Display the frozen lead-in, not thousands of recursive RSTs afterward. */
	hex_at(cpu, 3, game->pc, 4);
	hex_at(cpu, 13, game->last_pc, 4);
	hex_at(cpu, 21, game->last_opcode, 2);
	screen_set_bg(96, 0, 96);
	/* Rebuild the text every display cycle. A one-time text submission would
	 * alternate with the cleared half of the double buffer and be hard to read. */
	for (;;) {
		int i;
		text(16, 8, "GB TRACE V3 - OLDEST FIRST");
		text(16, 24, "PC   OP SP   HL   TOP  BANK");
		for (i = 0; i < game->trace_count; i++) {
			int n = (game->trace_next + GB_TRACE_LEN - game->trace_count + i) % GB_TRACE_LEN;
			const GbTrace *t = &game->trace[n];
			char row[] = "0000 00 0000 0000 0000 00";
			hex_at(row, 0, t->pc, 4);
			hex_at(row, 5, t->opcode, 2);
			hex_at(row, 8, t->sp, 4);
			hex_at(row, 13, t->hl, 4);
			hex_at(row, 18, t->stack_word, 4);
			hex_at(row, 23, t->bank, 2);
			text(16, 40 + i * 16, row);
		}
		if (game->trace_count) {
			const GbTrace *t = &game->trace[(game->trace_next + GB_TRACE_LEN - 1) % GB_TRACE_LEN];
			char regs[] = "AF 0000 BC 0000 DE 0000";
			hex_at(regs, 3, t->af, 4);
			hex_at(regs, 11, t->bc, 4);
			hex_at(regs, 19, t->de, 4);
			text(16, 172, regs);
		}
		text(16, 188, !game->trace_enabled ? "DETAILED TRACE DISABLED" :
			(game->trace_frozen ? "FROZEN BEFORE FIRST RST 38" : "LIVE HISTORY - NO RST 38"));
		text(16, 204, cpu);
		screen_flip();
	}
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

	/* Full register/stack snapshots on every opcode are for debugging, not
	 * normal gameplay on a 33 MHz CPU. Basic fault/RST provenance stays on. */
	game.trace_enabled = 0;

	/* The controller is sampled once per fixed Game Boy frame budget.  This
	 * intentionally keeps startup progressing when the ROM temporarily disables
	 * the Game Boy LCD, while screen_game's VSync supplies PS1 display pacing. */
	pads_init();
	screen_set_bg(0, 0, 0);
	int recursive_rst_frames = 0;
	/* One Game Boy frame per presented frame, presented on a fixed 30 Hz grid. */
	pace_vblanks = 2;
	int hud_on = 0, hud_combo_prev = 0, last_present_vb = VSync(-1);
	int hud_vb = 0, hud_render = 0;
	uint32_t hud_steps = 0, hud_idle = 0;
	for (;;) {
		uint16_t pad = read_pad0();
		int combo = ((uint16_t)~pad & (PAD_L1 | PAD_R1)) == (PAD_L1 | PAD_R1);
		if (combo && !hud_combo_prev)
			hud_on ^= 1; /* L1+R1 toggles the performance readout */
		hud_combo_prev = combo;
		const uint16_t *pixels = gb_emu_run_frame(&game, game_buttons(pad));
		if (game.fault)
			report_game_boy_fault(&game);
		/* White output alone is not a CPU failure: startup/fades and HRAM DMA
		 * delay routines can legitimately run while the framebuffer is blank.
		 * Stop only for the observed self-recursive RST $38 signature, sustained
		 * for 60 frames. Do not use the wrapping RST count as a validity flag. */
		if (game.rst38_first_seen && game.pc == 0x0038 &&
		    game.last_pc == 0x0038 && game.last_opcode == 0xFF &&
		    game.rom[0x0038] == 0xFF && pixels_are_white(pixels)) {
			if (++recursive_rst_frames >= 60)
				report_blank_game_boy_video(&game);
		} else {
			recursive_rst_frames = 0;
		}
		hud_steps = game.frame_steps;
		hud_idle = game.frame_idle_cycles;
		hud_render = game.frame_changed;
		if (hud_on) {
			/* VB = display refreshes the previous frame took (2 = 30 FPS, 3 = 20, 4 = 15);
			 * ST = Game Boy instructions interpreted; ID = % of the frame spent HALTed;
			 * RD = 1 if the picture was re-rendered and uploaded. */
			char line[40] = "VB 0 ST 00000 ID 000 RD 0";
			line[3] = (char)('0' + (hud_vb > 9 ? 9 : hud_vb));
			dec_at(line, 8, hud_steps, 5);
			dec_at(line, 17, hud_idle * 100u / 70224u, 3);
			line[24] = (char)('0' + (hud_render ? 1 : 0));
			text(8, 8, line);
		}
		screen_game(pixels, game.frame_changed);
		game.frame_changed = 0;
		{
			int now = VSync(-1);
			hud_vb = now - last_present_vb;
			last_present_vb = now;
		}
	}
	return 0;
}
