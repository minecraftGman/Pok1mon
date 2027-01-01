/* Plays the emulated Game Boy sound channels on PS1 SPU voices. */
#ifndef SPU_OUT_H
#define SPU_OUT_H

#include "gb_apu.h"

void spu_out_init(void);
void spu_out_update(const GbApu *apu, const uint8_t *io); /* once per frame */
void spu_out_mute(void); /* until the next update */

#endif
