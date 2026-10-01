#include "gb_header.h"

#include <string.h>

void gb_header_parse(const uint8_t *rom, size_t size, GbHeader *h) {
	memset(h, 0, sizeof(*h));
	h->size_ok = (size == GB_ROM_SIZE);
	if (size < 0x150)
		return;

	for (int i = 0; i < 16; i++) {
		uint8_t c = rom[0x134 + i];
		if (c == 0)
			break;
		h->title[i] = (c >= 32 && c < 127) ? (char) c : '?';
	}

	uint8_t sum = 0;
	for (int i = 0x134; i <= 0x14C; i++)
		sum = (uint8_t) (sum - rom[i] - 1);
	h->header_ok = (sum == rom[0x14D]);

	h->cart_type = rom[0x147];
	h->rom_banks = (rom[0x148] <= 8) ? (2 << rom[0x148]) : 0;

	if (strcmp(h->title, "POKEMON RED") == 0)
		h->version = GB_VERSION_RED;
	else if (strcmp(h->title, "POKEMON BLUE") == 0)
		h->version = GB_VERSION_BLUE;
}

int gb_header_is_supported(const GbHeader *h) {
	return h->version != GB_VERSION_UNKNOWN && h->size_ok && h->header_ok;
}

const char *gb_version_name(GbVersion v) {
	switch (v) {
	case GB_VERSION_RED:  return "Pokemon Red";
	case GB_VERSION_BLUE: return "Pokemon Blue";
	default:              return "Unknown";
	}
}
