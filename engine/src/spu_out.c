/* The SPU can play looped samples at any pitch, so each Game Boy channel is one voice
 * that never stops: pitch and volume follow the emulated registers, and silence is
 * volume zero. The samples are generated here at start-up.
 *
 * Changing waveform means pointing the voice's loop address at another sample. The voice
 * moves over when its current loop ends, without a click. That only works if the samples
 * do not carry a loop start flag, which would overwrite the address. */
#include "spu_out.h"

#include <hwregs_c.h>
#include <psxspu.h>

#define BLOCK_SAMPLES 28
#define BLOCK_BYTES   16
#define BASE_ADDR     0x1040 /* the SDK keeps a dummy sample at 0x1000 */
#define MAX_PITCH     0x3FFF /* 4x: 176.4 kHz */

/* ADPCM block flags: jump to the loop address after this block. */
#define LOOP_END 3

/* Pulse waves exist at several lengths. Long periods give low notes finer pitch steps;
 * short ones keep high notes under the SPU's maximum rate. */
#define PULSE_SIZES 5
static const uint8_t pulse_blocks[PULSE_SIZES] = {4, 2, 1, 1, 1};
static const uint8_t pulse_period[PULSE_SIZES] = {112, 56, 28, 14, 7};
static const uint8_t duty_eighths[4] = {1, 2, 4, 6};
static uint16_t pulse_addr[4][PULSE_SIZES];

/* The LFSR's output, one sample per clock, and averaged in groups of four for clocks
 * faster than the SPU can go. Index: [7-bit mode][averaged]. */
static const uint16_t noise_blocks[2][2] = {{1170, 292}, {127, 127}};
static uint16_t noise_addr[2][2];

/* 32 wave samples repeated 7 times fill 8 blocks exactly. Two copies, so one can be
 * replaced while the other plays. */
#define WAVE_BLOCKS 8
static uint16_t wave_addr[2];
static uint8_t  wave_slot, wave_seen, wave_loaded;

static uint8_t  noise_trigger;
static uint16_t playing[4]; /* sample address per voice */

/* ---- Sample generation ---- */

static uint32_t upload[64 / 4 * 2]; /* 8 blocks */
static uint32_t upload_addr;
static int      upload_len;

static void flush(void) {
	uint8_t *b = (uint8_t *)upload;
	int i, padded = (upload_len + 63) & ~63;
	if (!upload_len) return;
	for (i = upload_len; i < padded; i++) b[i] = 0;
	SpuSetTransferStartAddr(upload_addr);
	SpuWrite(upload, (size_t)padded);
	SpuIsTransferCompleted(SPU_TRANSFER_WAIT);
	upload_addr += (uint32_t)upload_len;
	upload_len = 0;
}

/* One block of plain 4-bit samples (-8..7) at full scale >> shift. */
static void emit_block(const int8_t *s, int shift, int flags) {
	uint8_t *b = (uint8_t *)upload + upload_len;
	int i;
	b[0] = (uint8_t)shift;
	b[1] = (uint8_t)flags;
	for (i = 0; i < BLOCK_SAMPLES / 2; i++)
		b[2 + i] = (uint8_t)((s[i * 2] & 15) | (s[i * 2 + 1] & 15) << 4);
	upload_len += BLOCK_BYTES;
	if (upload_len == (int)sizeof(upload)) flush();
}

static uint16_t here(void) { return (uint16_t)((upload_addr + (uint32_t)upload_len) >> 3); }

static void make_pulses(void) {
	int8_t s[BLOCK_SAMPLES];
	int d, z, b, i;
	for (d = 0; d < 4; d++) {
		/* 8 steps peak to peak, placed so that the average is zero whatever the
		 * duty: volume changes then cause no thump. */
		int high = duty_eighths[d];
		int low_level = -high, high_level = 8 - high;
		for (z = 0; z < PULSE_SIZES; z++) {
			int period = pulse_period[z];
			pulse_addr[d][z] = here();
			for (b = 0; b < pulse_blocks[z]; b++) {
				for (i = 0; i < BLOCK_SAMPLES; i++) {
					/* Average the ideal wave over the sample's width, in
					 * units of 1/8 sample. */
					int from = ((b * BLOCK_SAMPLES + i) % period) * 8;
					int edge = high * period;
					int over = edge - from;
					if (over < 0) over = 0;
					if (over > 8) over = 8;
					s[i] = (int8_t)(low_level + ((high_level - low_level) * over) / 8);
				}
				emit_block(s, 0, b == pulse_blocks[z] - 1 ? LOOP_END : 0);
			}
		}
	}
}

static void make_noise(void) {
	int8_t s[BLOCK_SAMPLES];
	int narrow, averaged, b, i, k;
	for (narrow = 0; narrow < 2; narrow++) {
		for (averaged = 0; averaged < 2; averaged++) {
			unsigned lfsr = 0x7FFF;
			noise_addr[narrow][averaged] = here();
			for (b = 0; b < noise_blocks[narrow][averaged]; b++) {
				for (i = 0; i < BLOCK_SAMPLES; i++) {
					int sum = 0;
					for (k = averaged ? 4 : 1; k; k--) {
						unsigned bit = (lfsr ^ (lfsr >> 1)) & 1;
						lfsr = (lfsr >> 1) | bit << 14;
						if (narrow) lfsr = (lfsr & ~0x40u) | bit << 6;
						sum += (lfsr & 1) ? -4 : 4;
					}
					s[i] = (int8_t)(averaged ? sum / 4 : sum);
				}
				emit_block(s, 0, b == noise_blocks[narrow][averaged] - 1 ? LOOP_END : 0);
			}
		}
	}
}

static void load_wave(const uint8_t *io, int slot) {
	int8_t s[BLOCK_SAMPLES];
	int b, i, n = 0;
	upload_addr = (uint32_t)wave_addr[slot] << 3;
	upload_len = 0;
	for (b = 0; b < WAVE_BLOCKS; b++) {
		for (i = 0; i < BLOCK_SAMPLES; i++, n = (n + 1) & 31) {
			uint8_t v = io[0x30 + (n >> 1)];
			s[i] = (int8_t)(((n & 1) ? (v & 15) : (v >> 4)) - 8);
		}
		/* 15 steps peak to peak against the pulses' 8, so half the scale. */
		emit_block(s, 1, b == WAVE_BLOCKS - 1 ? LOOP_END : 0);
	}
	flush();
}

/* ---- Voices ---- */

/* Restart a voice at `addr`, looping there. The loop address has to be valid at all
 * times: a voice that runs into anything else switches itself off for good. */
static void start_voice(int c, uint16_t addr) {
	SPU_CH_ADDR(c) = addr;
	SPU_KEY_ON1 = (uint16_t)(1 << c);
	SPU_KEY_ON2 = 0;
	SPU_CH_LOOP_ADDR(c) = addr;
	playing[c] = addr;
}

/* Move to another sample when the current loop ends. */
static void change_sample(int c, uint16_t addr) {
	if (!SPU_CH_ADSR_VOL(c)) start_voice(c, addr);
	SPU_CH_LOOP_ADDR(c) = addr;
	playing[c] = addr;
}

static void set_volume(int c, const GbApuChannel *ch, const uint8_t *io) {
	/* NR51 routes, NR50 scales by 1/8 to 8/8. The largest product, 120, comes out
	 * at 0.4 of full scale, so four channels together do not clip. */
	unsigned pan = io[0x25] >> c, master = io[0x24];
	unsigned v = ch->on ? ch->volume * 54u : 0;
	SPU_CH_VOL_L(c) = (uint16_t)((pan & 0x10) ? v * (((master >> 4) & 7) + 1) : 0);
	SPU_CH_VOL_R(c) = (uint16_t)((pan & 0x01) ? v * ((master & 7) + 1) : 0);
}

static uint16_t clamp_pitch(uint32_t p) {
	return (uint16_t)(p > MAX_PITCH ? MAX_PITCH : p);
}

void spu_out_init(void) {
	static const uint8_t silent_wave[0x40] = {0};
	int c;
	SpuInit();
	SpuSetTransferMode(SPU_TRANSFER_BY_DMA);
	upload_addr = BASE_ADDR;
	upload_len = 0;
	make_pulses();
	make_noise();
	flush();
	upload_addr = (upload_addr + 63) & ~63u;
	wave_addr[0] = (uint16_t)(upload_addr >> 3);
	wave_addr[1] = (uint16_t)((upload_addr + WAVE_BLOCKS * BLOCK_BYTES) >> 3);
	load_wave(silent_wave, 0);

	for (c = 0; c < 4; c++) {
		SPU_CH_VOL_L(c) = SPU_CH_VOL_R(c) = 0;
		SPU_CH_FREQ(c) = 0x1000;
		SPU_CH_ADSR1(c) = 0x00FF; /* instant attack, sustain at full level */
		SPU_CH_ADSR2(c) = 0x0000; /* and hold */
		start_voice(c, c < 2 ? pulse_addr[2][0] : (c == 2 ? wave_addr[0] : noise_addr[0][0]));
	}
	SPU_MASTER_VOL_L = SPU_MASTER_VOL_R = 0x3FFF;
}

void spu_out_update(const GbApu *apu, const uint8_t *io) {
	int c;
	for (c = 0; c < 2; c++) {
		const GbApuChannel *ch = &apu->ch[c];
		uint16_t addr = playing[c];
		if (ch->on) {
			/* f = 131072 / (2048 - x) Hz. Pitch 4096 is 44100 samples/s, so
			 * pitch = f * period * 4096 / 44100. */
			uint32_t divider = 2048u - ch->freq, p = 0;
			int z;
			for (z = 0; z < PULSE_SIZES; z++) {
				p = (1363511u >> z) / divider;
				if (p <= MAX_PITCH) break;
			}
			if (z == PULSE_SIZES) z--;
			SPU_CH_FREQ(c) = clamp_pitch(p);
			addr = pulse_addr[io[c ? 0x16 : 0x11] >> 6][z];
		}
		change_sample(c, addr);
		set_volume(c, ch, io);
	}

	if (apu->ch[2].on && (apu->wave_changes != wave_seen || !wave_loaded)) {
		wave_seen = apu->wave_changes;
		wave_loaded = 1;
		wave_slot ^= 1;
		load_wave(io, wave_slot);
	}
	/* 2097152 / (2048 - x) wave samples per second. */
	SPU_CH_FREQ(2) = clamp_pitch(194783u / (2048u - apu->ch[2].freq));
	change_sample(2, wave_addr[wave_slot]);
	set_volume(2, &apu->ch[2], io);

	{
		/* 262144 / (r * 2^s) Hz, with r = 0 counting as one half. */
		unsigned nr43 = io[0x22], r = nr43 & 7, narrow = (nr43 >> 3) & 1;
		uint32_t p = (r ? 24348u / r : 48696u) >> (nr43 >> 4);
		int averaged = p > MAX_PITCH;
		uint16_t addr = noise_addr[narrow][averaged];
		SPU_CH_FREQ(3) = clamp_pitch(averaged ? p >> 2 : p);
		set_volume(3, &apu->ch[3], io);
		/* A trigger restarts the sequence. The samples are up to a second long, so
		 * a change of sample cannot wait for the loop either. */
		if (addr != playing[3] || apu->ch[3].triggers != noise_trigger) {
			noise_trigger = apu->ch[3].triggers;
			start_voice(3, addr);
		} else {
			change_sample(3, addr);
		}
	}
}

void spu_out_mute(void) {
	int c;
	for (c = 0; c < 4; c++) SPU_CH_VOL_L(c) = SPU_CH_VOL_R(c) = 0;
}
