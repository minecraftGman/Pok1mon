/* Game Boy sound hardware, at register level.
 *
 * This models what each channel is playing (pitch, volume, duty, length, envelope,
 * sweep). It produces no samples: the frontend plays the result on real voices. */
#ifndef GB_APU_H
#define GB_APU_H

#include <stdint.h>

#define GB_APU_TICK 8192 /* CPU cycles per 512 Hz frame sequencer step */

typedef struct {
	uint8_t  on;        /* sounding: triggered, DAC enabled, length not expired */
	uint8_t  volume;    /* 0-15; for the wave channel 0, 4, 8 or 15 */
	uint8_t  triggers;  /* incremented on every trigger */
	uint8_t  env_timer;
	uint16_t freq;      /* 11-bit frequency register (channels 0-2) */
	uint16_t length;
} GbApuChannel;

typedef struct {
	GbApuChannel ch[4]; /* pulse 1, pulse 2, wave, noise */
	uint8_t  step;
	uint8_t  sweep_timer, sweep_on, sweep_negated;
	uint16_t sweep_freq;
	uint8_t  wave_changes; /* incremented when wave RAM changes */
} GbApu;

/* `io` is the $FF00 page; the APU owns $10-$3F of it. */
void    gb_apu_reset(GbApu *apu, uint8_t *io);
void    gb_apu_write(GbApu *apu, uint8_t *io, uint8_t reg, uint8_t value);
uint8_t gb_apu_read(const GbApu *apu, const uint8_t *io, uint8_t reg);
void    gb_apu_tick(GbApu *apu, uint8_t *io); /* call every GB_APU_TICK cycles */

#endif
