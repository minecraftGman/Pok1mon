/* Runs a Game Boy ROM without a PS1, for the conformance tests:
 *   run_rom game.gb frames
 * Prints whatever text is on the screen (assuming the tile numbers are ASCII, as in most
 * test ROMs) and a hash of the picture. */
#include <stdio.h>
#include <stdlib.h>

#include "gb_emu.h"

static GbEmu   gb;
static uint8_t rom[0x200000];

int main(int argc, char **argv) {
	FILE *f = argc == 3 ? fopen(argv[1], "rb") : 0;
	uint32_t hash = 2166136261u;
	size_t size;
	int i, x, y;
	if (!f) {
		fprintf(stderr, "usage: run_rom game.gb frames\n");
		return 2;
	}
	size = fread(rom, 1, sizeof(rom), f);
	fclose(f);
	if (gb_emu_init(&gb, rom, size) != 0) {
		fprintf(stderr, "unsupported ROM size\n");
		return 2;
	}
	for (i = atoi(argv[2]); i > 0 && !gb.fault; i--) gb_emu_run_frame(&gb, 0);
	if (gb.fault) printf("CPU fault: opcode %02X at %04X\n", gb.fault_opcode, gb.fault_pc);

	for (y = 0; y < GB_SCREEN_H; y++)
		for (x = 0; x < GB_SCREEN_W; x++)
			hash = (hash ^ (uint32_t)gb_emu_shade(&gb, x, y)) * 16777619u;
	for (y = 0; y < 18; y++) {
		const uint8_t *row = gb.vram + ((gb.io[0x40] & 8) ? 0x1C00 : 0x1800) +
			((y + gb.io[0x42] / 8) & 31) * 32;
		int end = 20;
		while (end && (row[end - 1] <= ' ' || row[end - 1] > '~')) end--;
		for (x = 0; x < end; x++) putchar(row[x] >= ' ' && row[x] <= '~' ? row[x] : ' ');
		if (end) putchar('\n');
	}
	printf("picture %08x\n", (unsigned)hash);
	return 0;
}
