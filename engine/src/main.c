/* Pokemon Red/Blue for PlayStation: start-up, controller and pacing.
 *
 * No game data is compiled in. pkmn-ps1-builder puts the user's own ROM, compressed, in
 * front of this program (src/pack.rs). The console loads the two together while its logo is
 * on screen. The logo is left there until the game has its first picture. */
#include <stdint.h>
#include <string.h>
#include <psxapi.h>
#include <psxgpu.h>
#include <psxpad.h>

#include "gb_emu.h"
#include "gb_header.h"
#include "irq.h"
#include "save_card.h"
#include "spu_out.h"
#include "unpack.h"
#include "video.h"

#define PAD_BUF_SIZE 34
/* Frames that may go undrawn in a row while catching up. */
#define MAX_SKIP 4

/* Filled in by the BIOS at every vertical blank. */
static uint8_t pad_buffers[2][PAD_BUF_SIZE] __attribute__((aligned(4)));

/* Memory: the ROM from here to 1 MiB up, then a gap, then this program. The packed ROM is
 * loaded right in front of the program and unpacked in place. */
#define ROM ((uint8_t *)0x80010000)
#define PROGRAM 0x80150000 /* set in CMakeLists.txt */
typedef struct {
	uint32_t magic, packed_size, size, checksum;
} Payload;
#define PAYLOAD ((const volatile Payload *)(PROGRAM - sizeof(Payload)))
#define PAYLOAD_MAGIC 0x315A4B50 /* "PKZ1" */

static GbEmu   game;

static void hang(void) {
	for (;;) __asm__ volatile("");
}

static void pads_init(void) {
	/* "No controller" until the first poll. */
	memset(pad_buffers, 0xFF, sizeof(pad_buffers));
	InitPAD(pad_buffers[0], PAD_BUF_SIZE, pad_buffers[1], PAD_BUF_SIZE);
	StartPAD();
	ChangeClearPAD(0);
}

static uint16_t pad_pressed(void) {
	const PADTYPE *pad = (const PADTYPE *)pad_buffers[0];
	/* Nonzero status: nothing usable is plugged in. Buttons are active low. */
	return pad->stat ? 0 : (uint16_t)~pad->btn;
}

static uint8_t game_buttons(void) {
	static const struct { uint16_t pad; uint8_t gb; } map[] = {
		{PAD_RIGHT, GB_BTN_RIGHT}, {PAD_LEFT, GB_BTN_LEFT},
		{PAD_UP, GB_BTN_UP}, {PAD_DOWN, GB_BTN_DOWN},
		{PAD_CROSS | PAD_SQUARE, GB_BTN_A}, {PAD_CIRCLE | PAD_TRIANGLE, GB_BTN_B},
		{PAD_SELECT, GB_BTN_SELECT}, {PAD_START, GB_BTN_START}
	};
	uint16_t pressed = pad_pressed();
	uint8_t out = 0;
	unsigned i;
	for (i = 0; i < sizeof(map) / sizeof(map[0]); i++)
		if (pressed & map[i].pad) out |= map[i].gb;
	return out;
}

static char *put_hex(char *out, unsigned value, int digits) {
	while (digits--) *out++ = "0123456789ABCDEF"[(value >> (digits * 4)) & 15];
	return out;
}

/* The game executed something no working ROM contains. Show where, and stop. */
static void report_crash(const char *what) {
	char where[] = "OP 00 PC 0000 BANK 00";
	char regs[] = "AF 0000 BC 0000 DE 0000 HL 0000";
	char stack[] = "SP 0000 TOP 0000";
	put_hex(where + 3, game.fault ? game.fault_opcode : gb_emu_read(&game, game.pc), 2);
	put_hex(where + 9, game.fault ? game.fault_pc : game.pc, 4);
	put_hex(where + 19, game.rom_bank, 2);
	put_hex(regs + 3, game.af, 4);
	put_hex(regs + 11, game.bc, 4);
	put_hex(regs + 19, game.de, 4);
	put_hex(regs + 27, game.hl, 4);
	put_hex(stack + 3, game.sp, 4);
	put_hex(stack + 12, gb_emu_read(&game, game.sp) |
		(unsigned)gb_emu_read(&game, (uint16_t)(game.sp + 1)) << 8, 4);
	video_message(96, 48, 0, what, where, regs, stack);
	hang();
}

static const char *unpack_rom(void) {
	const Payload p = *PAYLOAD;
	uint32_t sum = 0;
	size_t i;
	if (p.magic != PAYLOAD_MAGIC || p.size != GB_ROM_SIZE) return "No game in this program";
	if (!unpack(ROM, GB_ROM_SIZE, (const uint8_t *)(PROGRAM - sizeof(Payload) - p.packed_size), p.packed_size))
		return "The game data is damaged";
	for (i = 0; i < GB_ROM_SIZE / 4; i++) sum += ((const uint32_t *)ROM)[i];
	return sum == p.checksum ? 0 : "The game data is damaged";
}

static void run_game(void) {
	unsigned done = video_frames_due();
	int skipped = 0, blank_loops = 0;
	const char *notice;
	for (;;) {
		int behind = (int)(video_frames_due() - done);
		if (behind > MAX_SKIP * 2) {
			/* Hopelessly late, or just back from a pause: do not race. */
			done += (unsigned)behind;
			behind = 0;
		}
		notice = save_update(&game);
		/* One frame behind is normal: the GPU draws one picture while the CPU works on the
		 * next, and if that ends just after a vertical blank it is shown at the one after.
		 * Skipping a frame over it would only repeat the situation, at half the rate. */
		game.skip_render = behind > 1 && skipped < MAX_SKIP;
		gb_emu_run_frame(&game, game_buttons());
		done++;
		spu_out_update(&game.apu, game.io);

		if (game.fault) report_crash("Game Boy CPU fault");
		/* Blank ROM is full of RST $38s: thousands per frame, for a whole second,
		 * mean the game has run off into it. */
		blank_loops = game.rst38_loop > 1000 ? blank_loops + 1 : 0;
		if (blank_loops > 60) report_crash("Game Boy crash (RST 38)");

		if (game.skip_render) {
			skipped++;
			continue;
		}
		skipped = 0;
		video_present(&game, notice);
		while ((int)(video_frames_due() - done) < 0) __asm__ volatile("");
	}
}

int main(int argc, const char **argv) {
	GbHeader header;
	const char *error;
	(void)argc;
	(void)argv;
	/* Everything that takes time comes before video_init, which clears the screen. */
	irq_init();
	error = unpack_rom();
	if (!error) {
		gb_header_parse(ROM, GB_ROM_SIZE, &header);
		if (!gb_header_is_supported(&header) || gb_emu_init(&game, ROM, GB_ROM_SIZE) != 0)
			error = "Unsupported game";
	}
	spu_out_init();
	pads_init();
	if (!error) save_init(&game, header.version); /* the BIOS takes a second over this */
	video_init();
	if (error) {
		video_message(96, 48, 0, error, "Make the disc again", 0, 0);
		hang();
	}
	run_game();
	return 0;
}
