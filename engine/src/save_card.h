/* Keeps the emulated cartridge's battery RAM on the memory card in slot 1. */
#ifndef SAVE_CARD_H
#define SAVE_CARD_H

#include "gb_emu.h"
#include "gb_header.h"

typedef enum {
	SAVE_LOADED,      /* the card's save is now in sram */
	SAVE_NEW,         /* a usable card, without a save for this game */
	SAVE_NO_CARD,
	SAVE_UNFORMATTED,
	SAVE_CARD_FULL,
	SAVE_IO_ERROR,
	SAVE_BAD_FILE,    /* there is a file, but not one this program wrote */
	SAVE_CONFLICT     /* the card holds a different save from the one being played */
} SaveStatus;

/* Call once, after InitPAD/StartPAD and gb_emu_init. Starts reading the save. */
void save_init(GbEmu *gb, GbVersion version);

/* Call once per frame. Reads the save while the game's intro runs; the game is held up only
 * if it asks for the save before it is there. After that, whenever the game has finished
 * writing a save, copies what changed to the card. All in the background. Returns a notice
 * to show, or null. */
const char *save_update(GbEmu *gb);

#endif
