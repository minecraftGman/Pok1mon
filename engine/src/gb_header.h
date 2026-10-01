/* Game Boy ROM header parsing. Pure C, no PS1 dependencies, so it is unit-tested on the host. */
#ifndef GB_HEADER_H
#define GB_HEADER_H

#include <stddef.h>
#include <stdint.h>

#define GB_ROM_SIZE 0x100000u /* Pokemon Red/Blue: 1 MiB (64 banks of 16 KiB) */

typedef enum {
	GB_VERSION_UNKNOWN = 0,
	GB_VERSION_RED,
	GB_VERSION_BLUE
} GbVersion;

typedef struct {
	char      title[17];
	GbVersion version;
	int       size_ok;    /* exactly GB_ROM_SIZE bytes            */
	int       header_ok;  /* header checksum at 0x14D matches     */
	int       cart_type;  /* byte 0x147                           */
	int       rom_banks;  /* from byte 0x148, 0 if invalid        */
} GbHeader;

void gb_header_parse(const uint8_t *rom, size_t size, GbHeader *out);

/* 1 if the ROM is a structurally valid Red or Blue image. */
int gb_header_is_supported(const GbHeader *h);

const char *gb_version_name(GbVersion v);

#endif
