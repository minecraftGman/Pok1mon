/* DMG Game Boy: MBC3 mapper, timers, interrupts, LCD and scheduling.
 *
 * Nothing here is stepped per instruction. Each source of interrupts or visible change
 * has an absolute time in gb->ev, the CPU runs uninterrupted to the earliest of them,
 * and registers such as LY, DIV and TIMA are derived from the clock when they are read. */
#include "gb_internal.h"

#include <string.h>

/* Registers, as offsets into the $FF00 page. */
#define P1   0x00
#define SB   0x01
#define SC   0x02
#define DIV  0x04
#define TIMA 0x05
#define TMA  0x06
#define TAC  0x07
#define IF_  0x0F
#define LCDC 0x40
#define STAT 0x41
#define SCY  0x42
#define SCX  0x43
#define LY   0x44
#define LYC  0x45
#define DMA  0x46
#define BGP  0x47
#define OBP0 0x48
#define OBP1 0x49
#define WY   0x4A
#define WX   0x4B
#define IE   0xFF

#define NEVER 0x40000000u /* far enough ahead to be out of the way, within int32 range */
#define SERIAL_CYCLES 4096 /* one byte on the internal clock */

#ifndef __mips__
GbHot gb_hot_state;
#endif

static const uint8_t timer_shift[4] = {10, 4, 6, 8};

/* 2bpp bit plane byte -> 4bpp pixels, leftmost pixel in the low nibble. */
static uint32_t plane[256];

static uint32_t now(void) { return HOT->target - (uint32_t)HOT->cyc; }

/* End the CPU's slice after the current instruction, without moving the clock. */
static void kick(void) {
	HOT->target -= (uint32_t)HOT->cyc;
	HOT->cyc = 0;
}

static void request(GbEmu *gb, uint8_t bit) { gb->io[IF_] |= bit; }

/* ---- Memory map ------------------------------------------------------------------ */

static void map_rom(GbEmu *gb) {
	const uint8_t *p = gb->rom + ((size_t)gb->rom_bank << 14) - 0x4000;
	int i;
	for (i = 4; i < 8; i++) HOT->rd[i] = p;
}

static void map_sram(GbEmu *gb) {
	const uint8_t *p = 0;
	if (gb->ram_enabled && gb->ram_bank < 4) {
		if (gb->ram_bank && gb->before_sram) gb->before_sram();
		p = gb->sram + ((size_t)gb->ram_bank << 13) - 0xA000;
	}
	/* Writes always take the slow path, which records what needs saving. */
	HOT->rd[0xA] = HOT->rd[0xB] = p;
}

static void map_all(GbEmu *gb) {
	int i;
	memset(HOT->rd, 0, sizeof(HOT->rd));
	memset(HOT->wr, 0, sizeof(HOT->wr));
	for (i = 0; i < 4; i++) HOT->rd[i] = gb->rom;
	map_rom(gb);
	HOT->rd[8] = HOT->rd[9] = gb->vram - 0x8000;
	map_sram(gb);
	HOT->rd[0xC] = HOT->rd[0xD] = HOT->wr[0xC] = HOT->wr[0xD] = gb->wram - 0xC000;
	HOT->rd[0xE] = HOT->wr[0xE] = gb->wram - 0xE000;
}

/* ---- Timers ---------------------------------------------------------------------- */

static void timer_sync(GbEmu *gb, uint32_t t) {
	unsigned s = timer_shift[gb->io[TAC] & 3];
	uint32_t ticks;
	if (gb->io[TAC] & 4) {
		ticks = ((t - gb->div_base) >> s) - ((gb->tima_time - gb->div_base) >> s);
		gb->io[TIMA] = (uint8_t)(gb->io[TIMA] + ticks);
	}
	gb->tima_time = t;
}

static void timer_schedule(GbEmu *gb) {
	unsigned s = timer_shift[gb->io[TAC] & 3];
	uint32_t tick;
	if (!(gb->io[TAC] & 4)) {
		gb->ev[GB_EV_TIMER] = gb->tima_time + NEVER;
		return;
	}
	tick = ((gb->tima_time - gb->div_base) >> s) + (256u - gb->io[TIMA]);
	gb->ev[GB_EV_TIMER] = gb->div_base + (tick << s);
}

static void timer_event(GbEmu *gb) {
	uint32_t t = gb->ev[GB_EV_TIMER];
	if (gb->io[TAC] & 4) {
		gb->io[TIMA] = gb->io[TMA];
		request(gb, 4);
	}
	gb->tima_time = t;
	timer_schedule(gb);
}

/* ---- LCD ------------------------------------------------------------------------- */

#define REV_NIBBLES(w) do { \
	(w) = ((w) >> 16) | ((w) << 16); \
	(w) = (((w) >> 8) & 0x00FF00FFu) | (((w) & 0x00FF00FFu) << 8); \
	(w) = (((w) >> 4) & 0x0F0F0F0Fu) | (((w) & 0x0F0F0F0Fu) << 4); \
} while (0)

/* All-ones nibbles wherever a 2-bit pixel is not colour 0. */
static uint32_t opaque(uint32_t w) {
	uint32_t m = (w | (w >> 1)) & 0x11111111u;
	return (m << 4) - m;
}

/* The DMG shows at most ten objects per line, chosen in OAM order; among those, the
 * smaller X wins and ties go to the earlier entry. */
static void find_sprites(GbEmu *gb) {
	int height = (gb->io[LCDC] & 4) ? 16 : 8;
	int i, y;
	memset(gb->line_sprite_count, 0, sizeof(gb->line_sprite_count));
	for (i = 0; i < 40; i++) {
		int top = gb->oam[i * 4] - 16, end = top + height;
		unsigned x = gb->oam[i * 4 + 1];
		if (top < 0) top = 0;
		if (end > GB_SCREEN_H) end = GB_SCREEN_H;
		for (y = top; y < end; y++) {
			uint8_t *list = gb->line_sprites[y];
			int n = gb->line_sprite_count[y];
			if (n == 10) continue;
			gb->line_sprite_count[y] = (uint8_t)(n + 1);
			while (n > 0 && gb->oam[list[n - 1] * 4 + 1] > x) {
				list[n] = list[n - 1];
				n--;
			}
			list[n] = (uint8_t)i;
		}
	}
	gb->sprites_dirty = 0;
}

static void draw_sprites(GbEmu *gb, uint32_t *row, int y) {
	uint32_t covered[GB_ROW_WORDS];
	int tall = gb->io[LCDC] & 4;
	int i, n = gb->line_sprite_count[y];
	if (!n) return;
	memset(covered, 0, sizeof(covered));
	for (i = 0; i < n; i++) {
		const uint8_t *o = &gb->oam[gb->line_sprites[y][i] * 4];
		unsigned flags = o[3], tile = o[2];
		int x = o[1] - 8, dy = y - (o[0] - 16);
		int word = x >> 3, shift = (x & 7) * 4, half;
		uint32_t w, m;
		if (flags & 0x40) dy = (tall ? 15 : 7) - dy;
		if (tall) tile = (tile & 0xFE) | (unsigned)(dy >> 3);
		w = gb->tiles[tile][dy & 7];
		if (!w) continue;
		if (flags & 0x20) REV_NIBBLES(w);
		m = opaque(w);
		w |= m & ((flags & 0x10) ? 0x88888888u : 0x44444444u);
		for (half = 0; half < 2; half++, word++) {
			uint32_t hw, hm;
			if (half == 0) {
				hw = w << shift;
				hm = m << shift;
			} else {
				if (!shift) break;
				hw = w >> (32 - shift);
				hm = m >> (32 - shift);
			}
			if ((unsigned)word >= GB_ROW_WORDS) continue;
			hm &= ~covered[word];
			/* An object hidden behind the background still hides the objects
			 * below it. */
			covered[word] |= hm;
			if (flags & 0x80) hm &= ~opaque(row[word]);
			row[word] = (row[word] & ~hm) | (hw & hm);
		}
	}
}

/* Tile numbers are signed relative to $9000 unless LCDC bit 4 is set. */
static uint32_t (*tile_base(GbEmu *gb, unsigned *flip))[8] {
	if (gb->io[LCDC] & 0x10) {
		*flip = 0;
		return gb->tiles;
	}
	*flip = 0x80;
	return gb->tiles + 128;
}

/* Fill `lines` screen lines from y on with one row of a tile map, starting `row` lines into
 * the tiles and `scroll` pixels into the map. All lines must be within the same row of tiles.
 *
 * Going down each tile before moving to the next one means one look at the map for up to
 * eight words of picture, and reading tile data in order. */
static void draw_tile_row(GbEmu *gb, int y, int lines, const uint8_t *map, unsigned row,
	unsigned scroll) {
	unsigned flip, fine = (scroll & 7) * 4, tx = scroll >> 3;
	uint32_t (*tiles)[8] = tile_base(gb, &flip);
	uint32_t *out = gb->fb[y];
	uint32_t *const last = out + GB_ROW_WORDS;

	if (!fine) {
		for (; out != last; out++) {
			const uint32_t *t = &tiles[map[tx] ^ flip][row], *end = t + lines;
			uint32_t *o = out;
			tx = (tx + 1) & 31;
			do {
				*o = *t++;
				o += GB_ROW_WORDS;
			} while (t != end);
		}
	} else {
		/* Every word of the picture straddles two tiles. The part of the left one that
		 * is still needed waits in the scratchpad. */
		unsigned rest = 32 - fine;
		uint32_t *const kept = HOT->pixels;
		const uint32_t *t = &tiles[map[tx] ^ flip][row];
		int i;
		for (i = 0; i < lines; i++) kept[i] = t[i] >> fine;
		for (; out != last; out++) {
			const uint32_t *end;
			uint32_t *o = out, *k = kept;
			tx = (tx + 1) & 31;
			t = &tiles[map[tx] ^ flip][row];
			end = t + lines;
			do {
				uint32_t w = *t++;
				*o = *k | w << rest;
				*k++ = w >> fine;
				o += GB_ROW_WORDS;
			} while (t != end);
		}
	}
}

/* One line of a window that starts part of the way across. */
static void draw_window_line(GbEmu *gb, uint32_t *out, int wx, const uint8_t *map, unsigned row) {
	unsigned flip, shift = (unsigned)(wx & 7) * 4;
	uint32_t (*tiles)[8] = tile_base(gb, &flip);
	int word = wx >> 3; /* -1 when the first tile is partly off screen */
	int i;
	if (!shift) {
		for (i = word; i < GB_ROW_WORDS; i++) out[i] = tiles[*map++ ^ flip][row];
	} else {
		uint32_t prev = 0;
		for (i = word; i < GB_ROW_WORDS; i++) {
			uint32_t t = tiles[*map++ ^ flip][row];
			uint32_t w = (t << shift) | (prev >> (32 - shift));
			if (i == word && i >= 0) w |= out[i] & ((1u << shift) - 1);
			if (i >= 0) out[i] = w;
			prev = t;
		}
	}
}

static void render_lines(GbEmu *gb, int y0, int y1) {
	unsigned lcdc = gb->io[LCDC];
	int wx = gb->io[WX] - 7;
	/* First line with a window on it. */
	int wy = (lcdc & 0x21) == 0x21 && gb->io[WX] < 167 ? gb->io[WY] : GB_SCREEN_H;
	uint32_t palette = gb->io[BGP] | (uint32_t)gb->io[OBP0] << 8 | (uint32_t)gb->io[OBP1] << 16;
	int y;

	if (!(lcdc & 1)) palette &= ~0xFFu; /* background off: white, whatever BGP says */
	for (y = y0; y < y1; y++) gb->line_palette[y] = palette;

	if (lcdc & 1) {
		const uint8_t *map = gb->vram + ((lcdc & 8) ? 0x1C00 : 0x1800);
		/* The background, except where a full-width window covers it. */
		int end = wx <= 0 && wy < y1 ? wy : y1;
		for (y = y0; y < end;) {
			unsigned sy = (unsigned)(y + gb->io[SCY]) & 255, row = sy & 7;
			int lines = 8 - (int)row;
			if (lines > end - y) lines = end - y;
			draw_tile_row(gb, y, lines, map + (sy >> 3) * 32, row, gb->io[SCX]);
			y += lines;
		}
		map = gb->vram + ((lcdc & 0x40) ? 0x1C00 : 0x1800);
		for (y = y0 > wy ? y0 : wy; y < y1;) {
			unsigned row = gb->window_line & 7;
			const uint8_t *map_row = map + (gb->window_line >> 3) * 32;
			int lines = 1;
			if (wx <= 0) {
				lines = 8 - (int)row;
				if (lines > y1 - y) lines = y1 - y;
				draw_tile_row(gb, y, lines, map_row, row, (unsigned)-wx);
			} else {
				draw_window_line(gb, gb->fb[y], wx, map_row, row);
			}
			gb->window_line = (uint8_t)(gb->window_line + lines);
			y += lines;
		}
	} else {
		memset(gb->fb[y0], 0, (size_t)(y1 - y0) * sizeof(gb->fb[0]));
	}

	if (lcdc & 2) {
		if (gb->sprites_dirty) find_sprites(gb);
		for (y = y0; y < y1; y++) draw_sprites(gb, gb->fb[y], y);
	}
}

static void blank_picture(GbEmu *gb) {
	memset(gb->fb, 0, sizeof(gb->fb));
	memset(gb->line_palette, 0, sizeof(gb->line_palette));
	gb->picture_serial++;
}

/* Bring ly/line_start up to time t. Never crosses line 144 or the end of the frame:
 * both are events, handled before the CPU gets that far. */
static void lcd_sync(GbEmu *gb, uint32_t t) {
	uint32_t d = t - gb->line_start;
	if (d < GB_LINE_CYCLES) return;
	if (d < GB_LINE_CYCLES * 4) {
		do {
			gb->ly++;
			gb->line_start += GB_LINE_CYCLES;
			d -= GB_LINE_CYCLES;
		} while (d >= GB_LINE_CYCLES);
	} else {
		uint32_t n = d / GB_LINE_CYCLES;
		gb->ly = (uint8_t)(gb->ly + n);
		gb->line_start += n * GB_LINE_CYCLES;
	}
}

static uint8_t lcd_mode(const GbEmu *gb, uint32_t t) {
	uint32_t dot = t - gb->line_start;
	if (!(gb->io[LCDC] & 0x80)) return 0;
	if (gb->ly >= 144) return 1;
	return dot < 80 ? 2 : (dot < 252 ? 3 : 0);
}

/* STAT requests an interrupt when the OR of its enabled sources rises. */
static void stat_update(GbEmu *gb, uint32_t t) {
	uint8_t s = gb->io[STAT], line = 0;
	if (gb->io[LCDC] & 0x80) {
		uint8_t mode = lcd_mode(gb, t);
		line = (uint8_t)((mode == 0 && (s & 0x08)) || (mode == 1 && (s & 0x10)) ||
			(mode == 2 && (s & 0x20)) || ((s & 0x40) && gb->ly == gb->io[LYC]));
	}
	if (line && !gb->stat_line) request(gb, 2);
	gb->stat_line = line;
}

static void lcd_schedule(GbEmu *gb, uint32_t t) {
	uint8_t s = gb->io[STAT];
	uint32_t dot, next;
	if (!(gb->io[LCDC] & 0x80)) {
		gb->ev[GB_EV_PPU] = t + NEVER;
		return;
	}
	lcd_sync(gb, t);
	/* The two events that always matter: VBlank, and the wrap to line 0. */
	next = gb->line_start + (uint32_t)((gb->ly < 144 ? 144 : 154) - gb->ly) * GB_LINE_CYCLES;
	if (s & 0x28) {
		/* Mode interrupts: visit every mode change. */
		dot = t - gb->line_start;
		if (gb->ly < 144)
			next = gb->line_start + (dot < 80 ? 80 : (dot < 252 ? 252 : GB_LINE_CYCLES));
	}
	if ((s & 0x40) && gb->io[LYC] < 154) {
		/* Visit the start of line LYC, and its end so that the line falls again. */
		uint32_t at;
		if (gb->ly == gb->io[LYC]) at = gb->line_start + GB_LINE_CYCLES;
		else at = gb->line_start + (uint32_t)(gb->io[LYC] - gb->ly) * GB_LINE_CYCLES;
		if (gb->ly <= gb->io[LYC] && (int32_t)(at - next) < 0) next = at;
	}
	gb->ev[GB_EV_PPU] = next;
}

/* Draw the lines the beam has already passed, before something they depend on changes. */
static void lcd_catch_up(GbEmu *gb, uint32_t t) {
	int upto;
	if (gb->io[LCDC] & 0x80) {
		lcd_sync(gb, t);
		if (gb->ly < 144) {
			upto = gb->ly + (t - gb->line_start >= 80 ? 1 : 0);
			if (upto > gb->render_line) {
				if (gb->dirty && !gb->skip_render)
					render_lines(gb, gb->render_line, upto);
				gb->render_line = (uint8_t)upto;
			}
			if (upto) gb->dirty_next = 1;
		}
	}
	gb->dirty = 1;
}

static void lcd_vblank(GbEmu *gb) {
	request(gb, 1);
	if (gb->dirty && !gb->skip_render) {
		render_lines(gb, gb->render_line, GB_SCREEN_H);
		gb->picture_serial++;
		gb->dirty = 0;
	}
	gb->dirty |= gb->dirty_next;
	gb->dirty_next = 0;
	gb->render_line = 0;
	gb->window_line = 0;
	gb->frame_done = 1;
}

static void lcd_event(GbEmu *gb) {
	uint32_t t = gb->ev[GB_EV_PPU];
	uint8_t before = gb->ly;
	if (!(gb->io[LCDC] & 0x80)) {
		gb->ev[GB_EV_PPU] = t + NEVER;
		return;
	}
	lcd_sync(gb, t);
	if (gb->ly >= 154) gb->ly = (uint8_t)(gb->ly - 154);
	if (before < 144 && gb->ly == 144) lcd_vblank(gb);
	stat_update(gb, t);
	lcd_schedule(gb, t);
}

static void lcd_control(GbEmu *gb, uint8_t v) {
	uint32_t t = now();
	uint8_t old = gb->io[LCDC];
	if (v == old) return;
	lcd_catch_up(gb, t);
	gb->io[LCDC] = v;
	if ((v ^ old) & 4) gb->sprites_dirty = 1;
	if ((v ^ old) & 0x80) {
		gb->ly = 0;
		gb->line_start = t;
		gb->render_line = gb->window_line = 0;
		gb->stat_line = 0;
		if (!(v & 0x80)) blank_picture(gb);
		stat_update(gb, t);
		lcd_schedule(gb, t);
		kick();
	}
}

static void oam_dma(GbEmu *gb, uint8_t page) {
	uint16_t src = (uint16_t)(page << 8);
	const uint8_t *p = HOT->rd[src >> 12];
	uint32_t buf[0xA0 / 4], diff = 0;
	int i;
	if (page >= 0xFE) p = 0;
	if (p && !((uintptr_t)p & 3)) {
		const uint32_t *w = (const uint32_t *)(p + src), *o = (const uint32_t *)gb->oam;
		for (i = 0; i < 0xA0 / 4; i++) {
			buf[i] = w[i];
			diff |= w[i] ^ o[i];
		}
	} else {
		for (i = 0; i < 0xA0; i++) ((uint8_t *)buf)[i] = gb_emu_read(gb, (uint16_t)(src + i));
		diff = (uint32_t)memcmp(buf, gb->oam, 0xA0);
	}
	if (!diff) return;
	lcd_catch_up(gb, now());
	memcpy(gb->oam, buf, 0xA0);
	gb->sprites_dirty = 1;
}

/* ---- Events ----------------------------------------------------------------------- */

/* Handle everything due by time t. */
static void run_events(GbEmu *gb, uint32_t t) {
	if ((int32_t)(gb->ev[GB_EV_PPU] - t) <= 0) lcd_event(gb);
	if ((int32_t)(gb->ev[GB_EV_TIMER] - t) <= 0) timer_event(gb);
	if ((int32_t)(gb->ev[GB_EV_APU] - t) <= 0) {
		gb_apu_tick(&gb->apu, gb->io);
		gb->ev[GB_EV_APU] += GB_APU_TICK;
	}
	if ((int32_t)(gb->ev[GB_EV_SERIAL] - t) <= 0) {
		if ((gb->io[SC] & 0x81) == 0x81) {
			gb->io[SB] = 0xFF;
			gb->io[SC] &= 0x7F;
			request(gb, 8);
		}
		gb->ev[GB_EV_SERIAL] = t + NEVER;
	}
	if ((int32_t)(gb->ev[GB_EV_FRAME] - t) <= 0) gb->frame_done = 1;
}

/* The time of a register access. An event can fall between the start of an instruction
 * and its bus access; the access has to see its effects. */
static uint32_t access_time(GbEmu *gb) {
	uint32_t t = now();
	if (HOT->cyc <= 0) run_events(gb, t);
	return t;
}

/* ---- Slow bus paths --------------------------------------------------------------- */

static uint8_t io_read(GbEmu *gb, unsigned r) {
	uint32_t t;
	if (r >= 0x80) return gb->io[r];
	t = access_time(gb);
	if (r >= 0x10 && r < 0x40) return gb_apu_read(&gb->apu, gb->io, (uint8_t)r);
	switch (r) {
	case P1: {
		uint8_t out = (uint8_t)(0xCF | gb->io[P1]);
		if (!(out & 0x10)) out &= (uint8_t)~(gb->buttons & 0x0F);
		if (!(out & 0x20)) out &= (uint8_t)~(gb->buttons >> 4);
		return out;
	}
	case SB:  return gb->io[SB];
	case SC:  return (uint8_t)(gb->io[SC] | 0x7E);
	case DIV: return (uint8_t)((t - gb->div_base) >> 8);
	case TIMA:
		timer_sync(gb, t);
		return gb->io[TIMA];
	case TMA: return gb->io[TMA];
	case TAC: return (uint8_t)(gb->io[TAC] | 0xF8);
	case IF_: return (uint8_t)(gb->io[IF_] | 0xE0);
	case STAT:
		if (gb->io[LCDC] & 0x80) lcd_sync(gb, t);
		return (uint8_t)(0x80 | (gb->io[STAT] & 0x78) |
			(gb->ly == gb->io[LYC] ? 4 : 0) | lcd_mode(gb, t));
	case LY:
		if (gb->io[LCDC] & 0x80) lcd_sync(gb, t);
		return gb->ly;
	default:
		return (r >= LCDC && r <= WX) ? gb->io[r] : 0xFF;
	}
}

static void io_write(GbEmu *gb, unsigned r, uint8_t v) {
	uint32_t t;
	if (r >= 0x80) {
		gb->io[r] = v;
		if (r == IE) kick();
		return;
	}
	t = access_time(gb);
	if (r >= 0x10 && r < 0x40) {
		gb_apu_write(&gb->apu, gb->io, (uint8_t)r, v);
		return;
	}
	switch (r) {
	case P1: gb->io[P1] = v & 0x30; break;
	case SB: gb->io[SB] = v; break;
	case SC:
		gb->io[SC] = v;
		/* On the internal clock a transfer completes even with no cable: every
		 * bit shifted in reads as 1. On the external clock it never starts. */
		gb->ev[GB_EV_SERIAL] = t + ((v & 0x81) == 0x81 ? SERIAL_CYCLES : NEVER);
		kick();
		break;
	case DIV:
		timer_sync(gb, t);
		gb->div_base = t;
		timer_schedule(gb);
		kick();
		break;
	case TIMA:
		timer_sync(gb, t);
		gb->io[TIMA] = v;
		timer_schedule(gb);
		kick();
		break;
	case TMA: gb->io[TMA] = v; break;
	case TAC:
		timer_sync(gb, t);
		gb->io[TAC] = v & 7;
		timer_schedule(gb);
		kick();
		break;
	case IF_: gb->io[IF_] = v & 0x1F; kick(); break;
	case LCDC: lcd_control(gb, v); break;
	case STAT:
		gb->io[STAT] = v & 0x78;
		if (gb->io[LCDC] & 0x80) lcd_sync(gb, t);
		stat_update(gb, t);
		lcd_schedule(gb, t);
		kick();
		break;
	case LYC:
		gb->io[LYC] = v;
		if (gb->io[LCDC] & 0x80) lcd_sync(gb, t);
		stat_update(gb, t);
		lcd_schedule(gb, t);
		kick();
		break;
	case DMA:
		gb->io[DMA] = v;
		oam_dma(gb, v);
		break;
	case SCY: case SCX: case BGP: case OBP0: case OBP1: case WY: case WX:
		if (gb->io[r] == v) break;
		lcd_catch_up(gb, t);
		gb->io[r] = v;
		break;
	default: break; /* LY is read-only; the rest is unmapped */
	}
}

uint8_t gb_slow_read(GbEmu *gb, uint32_t a) {
	if (a >= 0xFF00) return io_read(gb, a & 0xFF);
	if (a >= 0xFEA0) return 0xFF;
	if (a >= 0xFE00) return gb->oam[a - 0xFE00];
	if (a >= 0xF000) return gb->wram[a - 0xE000];
	return 0xFF; /* cartridge RAM, disabled */
}

int32_t gb_ly_wait(const GbEmu *gb, int32_t period) {
	int32_t left = HOT->cyc, line;
	if (!(gb->io[LCDC] & 0x80)) return 0;
	line = (int32_t)(gb->line_start + GB_LINE_CYCLES - now());
	if (line < left) left = line;
	/* The last read that still sees this line is at least one cycle before the end. */
	return left > period ? (left - 1) / period * period : 0;
}

void gb_slow_write(GbEmu *gb, uint32_t a, uint32_t value) {
	uint8_t v = (uint8_t)value;
	if (a >= 0xFF00) {
		io_write(gb, a & 0xFF, v);
	} else if (a >= 0x8000 && a < 0xA000) {
		uint8_t *p = &gb->vram[a - 0x8000];
		if (*p == v) return;
		*p = v;
		gb->dirty = 1;
		if (a < 0x9800) {
			unsigned n = (a - 0x8000) >> 1;
			const uint8_t *row = &gb->vram[n * 2];
			((uint32_t *)gb->tiles)[n] = plane[row[0]] | plane[row[1]] << 1;
		}
	} else if (a >= 0xA000 && a < 0xC000) {
		uint32_t off;
		if (!gb->ram_enabled || gb->ram_bank > 3) return;
		off = ((uint32_t)gb->ram_bank << 13) + (a - 0xA000);
		if (gb->sram[off] == v) return;
		gb->sram[off] = v;
		gb->sram_dirty[off / GB_SRAM_SECTOR] = 1;
		gb->sram_writes++;
	} else if (a < 0x2000) {
		gb->ram_enabled = (v & 0x0F) == 0x0A;
		map_sram(gb);
	} else if (a < 0x4000) {
		v &= gb->rom_bank_mask;
		if (!v) v = 1;
		if (v == gb->rom_bank) return;
		gb->rom_bank = v;
		map_rom(gb);
	} else if (a < 0x6000) {
		/* 0-3 select RAM. 8-C are the MBC3 clock, which the Red/Blue cartridge
		 * does not have. */
		gb->ram_bank = v;
		map_sram(gb);
	} else if (a >= 0xFEA0) {
		return;
	} else if (a >= 0xFE00) {
		if (gb->oam[a - 0xFE00] == v) return;
		lcd_catch_up(gb, now());
		gb->oam[a - 0xFE00] = v;
		gb->sprites_dirty = 1;
	} else if (a >= 0xF000) {
		gb->wram[a - 0xE000] = v;
	}
}

uint8_t gb_emu_read(GbEmu *gb, uint16_t a) {
	const uint8_t *p = HOT->rd[a >> 12];
	return p ? p[a] : gb_slow_read(gb, a);
}

void gb_emu_write(GbEmu *gb, uint16_t a, uint8_t v) {
	uint8_t *p = HOT->wr[a >> 12];
	if (p) p[a] = v;
	else gb_slow_write(gb, a, v);
}

/* ---- Machine ---------------------------------------------------------------------- */

int gb_emu_init(GbEmu *gb, const uint8_t *rom, size_t rom_size) {
	int i, b;
	size_t banks = rom_size >> 14;
	if (!gb || !rom || banks < 2 || (banks & (banks - 1)) || banks > 128) return -1;
	memset(gb, 0, sizeof(*gb));
	for (i = 0; i < 256; i++) {
		plane[i] = 0;
		for (b = 0; b < 8; b++)
			if (i & (0x80 >> b)) plane[i] |= 1u << (b * 4);
	}
	gb->rom = rom;
	gb->rom_size = rom_size;
	gb->rom_bank = 1;
	gb->rom_bank_mask = (uint8_t)(banks - 1);
	HOT->target = 0;
	HOT->cyc = 0;
	HOT->half = HOT->sub = 0;
	map_all(gb);
	gb_cpu_init();

	/* State left by the monochrome boot ROM at cartridge entry. */
	gb->af = 0x01B0; gb->bc = 0x0013; gb->de = 0x00D8; gb->hl = 0x014D;
	gb->sp = 0xFFFE; gb->pc = 0x0100;
	gb->div_base = 0u - 0xABCCu;
	gb_apu_reset(&gb->apu, gb->io);
	gb->io[P1] = 0x00;
	gb->io[IF_] = 0x01;
	gb->io[LCDC] = 0x91;
	gb->io[BGP] = 0xFC;
	gb->io[OBP0] = gb->io[OBP1] = 0xFF;
	gb->dirty = gb->sprites_dirty = 1;
	timer_schedule(gb);
	lcd_schedule(gb, 0);
	gb->ev[GB_EV_APU] = GB_APU_TICK;
	gb->ev[GB_EV_SERIAL] = NEVER;
	return 0;
}

static void service_interrupt(GbEmu *gb, uint8_t pending) {
	int n = 0;
	while (!(pending & (1 << n))) n++;
	gb->ime = 0;
	gb->io[IF_] &= (uint8_t)~(1 << n);
	/* HOT->cyc is zero here, so a push that reaches I/O sees the right time. */
	gb_emu_write(gb, --gb->sp, (uint8_t)(gb->pc >> 8));
	gb_emu_write(gb, --gb->sp, (uint8_t)gb->pc);
	gb->pc = (uint16_t)(0x40 + n * 8);
	gb->now += 20;
}

void gb_emu_run_frame(GbEmu *gb, uint8_t buttons) {
	if (buttons & ~gb->buttons) request(gb, 0x10);
	gb->buttons = buttons;
	/* With the LCD off there is no VBlank to end the frame, and games spend a while
	 * like that when loading. With it on, VBlank always comes first. */
	gb->ev[GB_EV_FRAME] = gb->now + GB_FRAME_CYCLES + ((gb->io[LCDC] & 0x80) ? GB_LINE_CYCLES : 0);
	gb->frame_done = 0;
	gb->rst38_loop = 0;

	while (!gb->frame_done && !gb->fault) {
		uint8_t pending = (uint8_t)(gb->io[IF_] & gb->io[IE] & 0x1F);
		int i;
		HOT->target = gb->now;
		HOT->cyc = 0;
		if (pending) {
			gb->halted = 0;
			if (gb->ime && !gb->ei_pending) service_interrupt(gb, pending);
		}
		if (gb->ei_pending) {
			/* EI takes effect after the instruction that follows it. */
			HOT->target = gb->now + 1;
			HOT->cyc = 1;
			gb->ei_pending = 0;
			gb->ime = 1;
			gb_cpu_run(gb); /* DI clears ime again */
			gb->now = now();
		} else {
			uint32_t next = gb->ev[0];
			for (i = 1; i < GB_EV_COUNT; i++)
				if ((int32_t)(gb->ev[i] - next) < 0) next = gb->ev[i];
			if (gb->halted) {
				if ((int32_t)(next - gb->now) > 0) gb->now = next;
			} else {
				HOT->target = next;
				HOT->cyc = (int32_t)(next - gb->now);
				if (HOT->cyc > 0) gb_cpu_run(gb);
				gb->now = now();
			}
		}
		run_events(gb, gb->now);
	}
	HOT->target = gb->now;
	HOT->cyc = 0;
}

int gb_emu_shade(const GbEmu *gb, int x, int y) {
	unsigned c = (gb->fb[y][x >> 3] >> ((x & 7) * 4)) & 15;
	return (int)(gb->line_palette[y] >> ((c >> 2) * 8 + (c & 3) * 2)) & 3;
}
