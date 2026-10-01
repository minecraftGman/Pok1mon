/*
 * Pokemon Red/Blue for PlayStation - engine, milestone 0 (boot + ROM detection).
 *
 * The disc built by pkmn-ps1-builder contains the user's own ROM as \GAME.GB.
 * This program reads it, checks the header, and shows which version it found
 * (red screen = Red, blue screen = Blue). No game data is compiled in.
 */

#include <stdint.h>
#include <psxgpu.h>

#include "disc_read.h"
#include "gb_header.h"

#define SCREEN_W 320
#define SCREEN_H 240
#define OT_LEN   8
#define BUF_LEN  4096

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

	show(gb_version_name(h.version), "ROM loaded from disc", banks, "header ok");
	hang();
	return 0;
}
