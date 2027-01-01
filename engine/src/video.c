#include "video.h"

#include <hwregs_c.h>
#include <psxgpu.h>

/* The Game Boy's picture is 10:9 with square pixels. The PS1's are not square: on a
 * television, the 512-pixel mode's are a little over half as wide as they are tall. At
 * 400x216 the picture comes out within 3% of its proper shape, which makes the scale 2.5
 * across and 1.5 down.
 *
 * Repeating some pixels more often than others to get there makes lettering and outlines
 * visibly uneven. Instead, each pair of pixels becomes five (A A AB B B) across and three
 * (A AB B) down, where AB is an even mix. The whole picture is drawn twice for that, once
 * with the odd pixels out rounded to A and once, at 50% transparency, with them rounded to
 * B. Where both agree nothing changes; where they differ, the result is the mix.
 *
 * Two big polygons are by far the cheapest way to do this. The GPU charges for every row of
 * every primitive, so building the picture from narrow sprites takes it more than a frame.
 *
 * Which texel a pixel gets: the GPU steps u by 2/5 per pixel from a start half a texel in,
 * and v by 2/3. make_layer() places the polygons so that every sample lands well inside the texel
 * it is meant for, about 0.1 or more from the edge. */
#define SCREEN_W  512
#define MESSAGE_W 320 /* for screens of text, in letters of normal width */
#define SCREEN_H  240
#define GAME_W 400
#define GAME_H 216
#define GAME_X ((SCREEN_W - GAME_W) / 2)
#define GAME_Y ((SCREEN_H - GAME_H) / 2)

/* VRAM: the two pages fill x = 0..511. The picture is 8 texels into its texture page both
 * ways, because the polygons start a little before it. */
#define TEX_PAGE_X 512
#define TEX_MARGIN 8
#define TEX_X   (TEX_PAGE_X + TEX_MARGIN / 4) /* the emulator's 4bpp picture */
#define TEX_Y   TEX_MARGIN
#define CLUT_X  512
#define CLUT_Y  256
#define FONT_X  960

#define OT_LEN   4
#define PRIM_LEN 512 /* text and its background */

/* Lines can differ in palette, and each palette in a picture needs a CLUT. Any changes past
 * the last one share it. */
#define MAX_PALETTES 16

/* One of the two layers of one run of lines with the same palette. The area keeps it to
 * its own rows. */
typedef struct {
	DR_AREA area;
	POLY_FT4 quad;
} Layer;

typedef struct {
	DISPENV  disp;
	DRAWENV  draw;
	uint32_t ot[OT_LEN];
	uint8_t  prims[PRIM_LEN];
	uint8_t  used_for_text; /* needs clearing before the next picture */
} Page;

static Layer    layers[MAX_PALETTES][2];
static uint16_t cluts[MAX_PALETTES][16];
static DR_AREA  whole_page;

static Page pages[2];
static int  back;              /* page being drawn */
static volatile int flip_page; /* page to show once drawn, or -1 */
static volatile unsigned vblanks;


static void on_vblank(void) {
	vblanks++;
	/* Queue empty and GPU idle: the page is complete. If not, it waits a frame. */
	if (flip_page >= 0 && !DrawSync(1) && (GPU_GP1 & (1 << 26))) {
		PutDispEnv(&pages[flip_page].disp);
		SetDispMask(1);
		flip_page = -1;
	}
}

void video_init(void) {
	int i;
	ResetGraph(0);
	FntLoad(FONT_X, 0);
	for (i = 0; i < 2; i++) {
		SetDefDrawEnv(&pages[i].draw, 0, i * SCREEN_H, SCREEN_W, SCREEN_H);
		SetDefDispEnv(&pages[i].disp, 0, i * SCREEN_H, SCREEN_W, SCREEN_H);
		pages[i].used_for_text = 1; /* the BIOS's logo, in fact */
	}
	back = 0;
	flip_page = -1;
	VSyncCallback(on_vblank);
}

static uint8_t *begin(int width, int r, int g, int b) {
	Page *p = &pages[back];
	/* The page drawn last time must be on screen before the other one, which is
	 * still being displayed until then, can be reused. */
	while (flip_page >= 0) __asm__ volatile("");
	p->draw.clip.w = p->disp.disp.w = (int16_t)width;
	setRGB0(&p->draw, r, g, b);
	ClearOTagR(p->ot, OT_LEN);
	return p->prims;
}

static void end(void) {
	Page *p = &pages[back];
	DrawOTagEnv(&p->ot[OT_LEN - 1], &p->draw);
	flip_page = back;
	back ^= 1;
}

void video_message(int r, int g, int b, const char *l1, const char *l2,
	const char *l3, const char *l4) {
	const char *lines[4];
	uint8_t *next = begin(MESSAGE_W, r, g, b);
	int i;
	pages[back].draw.isbg = pages[back].used_for_text = 1;
	lines[0] = l1; lines[1] = l2; lines[2] = l3; lines[3] = l4;
	for (i = 0; i < 4; i++)
		if (lines[i]) next = FntSort(pages[back].ot, next, 24, 32 + i * 20, lines[i]);
	end();
	while (flip_page >= 0) __asm__ volatile("");
}

static void make_clut(uint16_t *out, uint32_t palette) {
	/* The soft off-white to black of a Game Boy screen, in the PS1's 15-bit format.
	 * The top bit is what makes a texel take part in blending. */
#define RGB(r, g, b) (0x8000 | (r) | (g) << 5 | (b) << 10)
	static const uint16_t shades[4] = {
		RGB(28, 28, 27), RGB(21, 21, 20), RGB(11, 11, 11), RGB(0, 0, 0)
	};
	int i;
	for (i = 0; i < 12; i++)
		out[i] = shades[(palette >> ((i >> 2) * 8 + (i & 3) * 2)) & 3];
	for (; i < 16; i++) out[i] = shades[3];
}

/* First row of layer `b` that shows line y. */
static int first_row(int y, int b) { return b ? (y * 3 + 1) / 2 - (y & 1) : (y * 3 + 1) / 2; }

/* Lines y0 to y1 with CLUT n. */
static void make_layer(Layer *l, int n, int y0, int y1, int b, int page_y) {
	/* u at screen column x is 0.1 + 2/5 x in the first layer and 0.3 + 2/5 x in the
	 * second; v at row y is 0.17 + 2/3 y and 0.5 + 2/3 y. */
	int x = GAME_X + (b ? 3 : 1) - 5, u = TEX_MARGIN + (b ? 1 : 0) - 2;
	int y = GAME_Y + (b ? 0 : 2) - 3, v = TEX_MARGIN + (b ? 0 : 1) - 2;
	POLY_FT4 *q = &l->quad;
	setDrawAreaXY(&l->area, GAME_X, page_y + GAME_Y + first_row(y0, b),
		GAME_X + GAME_W - 1, page_y + GAME_Y + first_row(y1, b) - 1);
	setPolyFT4(q);
	setShadeTex(q, 1);
	setSemiTrans(q, b);
	setXY4(q, x, y, x + GAME_W + 5, y, x, y + GAME_H + 3, x + GAME_W + 5, y + GAME_H + 3);
	setUV4(q, u, v, u + GB_SCREEN_W + 2, v, u, v + GB_SCREEN_H + 2,
		u + GB_SCREEN_W + 2, v + GB_SCREEN_H + 2);
	setTPage(q, 0, 0, TEX_PAGE_X, 0);
	setClut(q, CLUT_X, CLUT_Y + n);
	catPrim(&l->area, q);
}

/* Returns how many runs of lines there are. */
static int make_layers(const GbEmu *gb, int page_y) {
	int n = 0, y0 = 0;
	while (y0 < GB_SCREEN_H) {
		int y1 = y0 + 1, b;
		while (y1 < GB_SCREEN_H && (gb->line_palette[y1] == gb->line_palette[y0] || n == MAX_PALETTES - 1)) y1++;
		make_clut(cluts[n], gb->line_palette[y0]);
		for (b = 0; b < 2; b++) make_layer(&layers[n][b], n, y0, y1, b, page_y);
		n++;
		y0 = y1;
	}
	return n;
}

void video_present(const GbEmu *gb, const char *notice) {
	uint8_t *next = begin(SCREEN_W, 0, 0, 0);
	Page *p = &pages[back];
	RECT texture = {TEX_X, TEX_Y, GB_SCREEN_W / 4, GB_SCREEN_H};
	RECT clut = {CLUT_X, CLUT_Y, 16, MAX_PALETTES};
	int b, n, count;

	/* The border stays black, so clear it only after something else was there. */
	p->draw.isbg = p->used_for_text;
	p->used_for_text = 0;
	count = make_layers(gb, p->draw.clip.y);
	/* All first layers, then all second ones: at the border between two palettes the mix
	 * needs both. */
	setDrawArea(&whole_page, &p->draw.clip);
	addPrim(&p->ot[1], &whole_page);
	for (b = 1; b >= 0; b--)
		for (n = 0; n < count; n++) addPrims(&p->ot[2], &layers[n][b].area, &layers[n][b].quad);

	if (notice) {
		TILE *t = (TILE *)next;
		int len = 0;
		while (notice[len]) len++;
		setTile(t);
		setRGB0(t, 0, 0, 0);
		setXY0(t, GAME_X, GAME_Y);
		setWH(t, len * 8 + 8, 12);
		next += sizeof(*t);
		FntSort(&p->ot[0], next, GAME_X + 4, GAME_Y + 2, notice);
		addPrim(&p->ot[0], t); /* added last, drawn first */
	}

	LoadImage(&clut, (const uint32_t *)cluts);
	LoadImage(&texture, (const uint32_t *)gb->fb);
	end();
	/* gb->fb is read by DMA. Wait until only the drawing itself is left, so that the
	 * emulator can draw into it again. */
	while (DrawSync(1) > 1) __asm__ volatile("");
}

unsigned video_frames_due(void) {
	/* NTSC refreshes 59.826 times a second, close enough to run one for one. PAL
	 * needs six Game Boy frames for every five of its own. */
	unsigned v = vblanks;
	return GetVideoMode() == MODE_PAL ? v + v / 5 : v;
}
