/* Host-side unit test. Build: cc -I../src ../src/gb_header.c test_gb_header.c && ./a.out */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gb_header.h"

static uint8_t *make(const char *title) {
	uint8_t *r = calloc(1, GB_ROM_SIZE);
	memcpy(r + 0x134, title, strlen(title));
	r[0x148] = 5; /* 64 banks */
	uint8_t s = 0;
	for (int i = 0x134; i <= 0x14C; i++) s = (uint8_t) (s - r[i] - 1);
	r[0x14D] = s;
	return r;
}

int main(void) {
	GbHeader h;
	uint8_t *red = make("POKEMON RED"), *blue = make("POKEMON BLUE"), *other = make("TETRIS");

	gb_header_parse(red, GB_ROM_SIZE, &h);
	assert(h.version == GB_VERSION_RED && gb_header_is_supported(&h) && h.rom_banks == 64);

	gb_header_parse(blue, GB_ROM_SIZE, &h);
	assert(h.version == GB_VERSION_BLUE && gb_header_is_supported(&h));

	gb_header_parse(other, GB_ROM_SIZE, &h);
	assert(h.version == GB_VERSION_UNKNOWN && !gb_header_is_supported(&h));

	red[0x14D] ^= 1; /* corrupt checksum */
	gb_header_parse(red, GB_ROM_SIZE, &h);
	assert(!h.header_ok && !gb_header_is_supported(&h));

	gb_header_parse(blue, GB_ROM_SIZE - 1, &h); /* wrong size */
	assert(!h.size_ok && !gb_header_is_supported(&h));

	gb_header_parse(blue, 16, &h); /* truncated */
	assert(h.version == GB_VERSION_UNKNOWN);

	puts("gb_header tests passed");
	return 0;
}
