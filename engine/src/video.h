/* PS1 display: double buffering, the Game Boy picture, and text screens. */
#ifndef VIDEO_H
#define VIDEO_H

#include "gb_emu.h"

void video_init(void);

/* A full screen of up to four lines of text, shown until something else is drawn. */
void video_message(int r, int g, int b, const char *l1, const char *l2,
	const char *l3, const char *l4);

/* Shows the emulator's current picture, with an optional one-line notice over its top
 * left corner. Returns as soon as the GPU has the work; the page flip happens on its own
 * at the following vertical blank. */
void video_present(const GbEmu *gb, const char *notice);

/* Game Boy frames that should have been shown by now (59.73 Hz). */
unsigned video_frames_due(void);

#endif
