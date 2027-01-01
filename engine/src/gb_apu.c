#include "gb_apu.h"

#define NR10 0x10
#define NR11 0x11
#define NR12 0x12
#define NR14 0x14
#define NR22 0x17
#define NR30 0x1A
#define NR31 0x1B
#define NR32 0x1C
#define NR41 0x20
#define NR42 0x21
#define NR44 0x23
#define NR50 0x24
#define NR51 0x25
#define NR52 0x26

/* First register of each channel (NRx0). */
static const uint8_t base[4] = {0x10, 0x15, 0x1A, 0x1F};
static const uint8_t wave_volume[4] = {0, 15, 8, 4};

static int max_length(int c) { return c == 2 ? 256 : 64; }

static int dac_on(const uint8_t *io, int c) {
	return c == 2 ? (io[NR30] & 0x80) != 0 : (io[base[c] + 2] & 0xF8) != 0;
}

static uint16_t sweep_next(GbApu *apu, const uint8_t *io) {
	uint16_t delta = (uint16_t)(apu->sweep_freq >> (io[NR10] & 7));
	if (io[NR10] & 8) {
		apu->sweep_negated = 1;
		return (uint16_t)(apu->sweep_freq - delta);
	}
	return (uint16_t)(apu->sweep_freq + delta);
}

static void set_freq(GbApu *apu, uint8_t *io, uint16_t f) {
	apu->sweep_freq = apu->ch[0].freq = f;
	io[0x13] = (uint8_t)f;
	io[NR14] = (uint8_t)((io[NR14] & 0xF8) | (f >> 8));
}

static void clock_length(GbApu *apu, const uint8_t *io) {
	int c;
	for (c = 0; c < 4; c++) {
		GbApuChannel *ch = &apu->ch[c];
		if ((io[base[c] + 4] & 0x40) && ch->length && --ch->length == 0)
			ch->on = 0;
	}
}

static void trigger(GbApu *apu, uint8_t *io, int c) {
	GbApuChannel *ch = &apu->ch[c];
	ch->on = 1;
	ch->triggers++;
	if (!ch->length) {
		ch->length = (uint16_t)max_length(c);
		/* Length counters are clocked on even steps; a reload in the other half
		 * of the period loses the first tick. */
		if ((io[base[c] + 4] & 0x40) && (apu->step & 1)) ch->length--;
	}
	if (c != 2) {
		uint8_t env = io[base[c] + 2];
		ch->volume = env >> 4;
		ch->env_timer = (env & 7) ? (env & 7) : 8;
	}
	if (c == 0) {
		uint8_t sw = io[NR10];
		uint8_t period = (sw >> 4) & 7;
		apu->sweep_freq = ch->freq;
		apu->sweep_timer = period ? period : 8;
		apu->sweep_on = (sw & 0x77) != 0;
		apu->sweep_negated = 0;
		if ((sw & 7) && sweep_next(apu, io) > 2047) ch->on = 0;
	}
	if (!dac_on(io, c)) ch->on = 0;
}

void gb_apu_reset(GbApu *apu, uint8_t *io) {
	/* Register state the boot ROM leaves, after its chime has faded. */
	static const uint8_t init[0x17] = {
		0x80, 0xBF, 0xF3, 0xFF, 0xBF, 0xFF, 0x3F, 0x00, 0xFF, 0xBF, 0x7F, 0xFF,
		0x9F, 0xFF, 0xBF, 0xFF, 0xFF, 0x00, 0x00, 0xBF, 0x77, 0xF3, 0xF0
	};
	GbApu zero = {0};
	int i;
	*apu = zero;
	for (i = 0; i < 0x17; i++) io[0x10 + i] = init[i];
}

void gb_apu_write(GbApu *apu, uint8_t *io, uint8_t reg, uint8_t v) {
	int c, r;
	if (reg >= 0x30) {
		if (io[reg] != v) {
			io[reg] = v;
			apu->wave_changes++;
		}
		return;
	}
	if (reg == NR52) {
		if (!(v & 0x80) && (io[NR52] & 0x80)) {
			for (r = NR10; r < NR52; r++) io[r] = 0;
			for (c = 0; c < 4; c++) {
				apu->ch[c].on = 0;
				apu->ch[c].volume = 0;
				apu->ch[c].freq = 0;
			}
			apu->sweep_on = 0;
		} else if ((v & 0x80) && !(io[NR52] & 0x80)) {
			apu->step = 0;
		}
		io[NR52] = v & 0x80;
		return;
	}
	c = (reg - 0x10) / 5;
	r = (reg - 0x10) % 5;
	if (!(io[NR52] & 0x80)) {
		/* Powered off: only the length counters are writable on the DMG. */
		if (c < 4 && r == 1)
			apu->ch[c].length = (uint16_t)(max_length(c) - (c == 2 ? v : (v & 0x3F)));
		return;
	}
	if (reg > NR52) return;
	if (c >= 4) { /* NR50, NR51 */
		io[reg] = v;
		return;
	}
	switch (r) {
	case 0:
		if (reg == NR10 && apu->sweep_negated && !(v & 8)) apu->ch[0].on = 0;
		io[reg] = v;
		if (reg == NR30 && !(v & 0x80)) apu->ch[2].on = 0;
		break;
	case 1:
		io[reg] = v;
		apu->ch[c].length = (uint16_t)(max_length(c) - (c == 2 ? v : (v & 0x3F)));
		break;
	case 2:
		io[reg] = v;
		if (c == 2) apu->ch[2].volume = wave_volume[(v >> 5) & 3];
		else if (!dac_on(io, c)) apu->ch[c].on = 0;
		break;
	case 3:
		io[reg] = v;
		if (c != 3) apu->ch[c].freq = (uint16_t)((apu->ch[c].freq & 0x700) | v);
		break;
	default: {
		/* Enabling the length counter in the half of its period that will not
		 * clock it does so immediately. */
		uint8_t old = io[reg];
		io[reg] = v;
		if (c != 3) apu->ch[c].freq = (uint16_t)((apu->ch[c].freq & 0xFF) | ((v & 7) << 8));
		if ((v & 0x40) && !(old & 0x40) && (apu->step & 1) && apu->ch[c].length &&
		    --apu->ch[c].length == 0 && !(v & 0x80))
			apu->ch[c].on = 0;
		if (v & 0x80) trigger(apu, io, c);
		break;
	}
	}
}

uint8_t gb_apu_read(const GbApu *apu, const uint8_t *io, uint8_t reg) {
	static const uint8_t mask[0x20] = {
		0x80, 0x3F, 0x00, 0xFF, 0xBF, 0xFF, 0x3F, 0x00, 0xFF, 0xBF, 0x7F, 0xFF,
		0x9F, 0xFF, 0xBF, 0xFF, 0xFF, 0x00, 0x00, 0xBF, 0x00, 0x00, 0x70, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
	};
	uint8_t v;
	int c;
	if (reg >= 0x30) return io[reg];
	v = (uint8_t)(io[reg] | mask[reg - 0x10]);
	if (reg == NR52)
		for (c = 0; c < 4; c++) v |= (uint8_t)(apu->ch[c].on << c);
	return v;
}

void gb_apu_tick(GbApu *apu, uint8_t *io) {
	int c;
	if (!(io[NR52] & 0x80)) return;
	if (!(apu->step & 1)) clock_length(apu, io);
	if ((apu->step & 3) == 2 && apu->sweep_timer && --apu->sweep_timer == 0) {
		uint8_t period = (io[NR10] >> 4) & 7;
		apu->sweep_timer = period ? period : 8;
		if (apu->sweep_on && period) {
			uint16_t f = sweep_next(apu, io);
			if (f > 2047) {
				apu->ch[0].on = 0;
			} else if (io[NR10] & 7) {
				set_freq(apu, io, f);
				if (sweep_next(apu, io) > 2047) apu->ch[0].on = 0;
			}
		}
	}
	if (apu->step == 7) {
		for (c = 0; c < 4; c++) {
			GbApuChannel *ch = &apu->ch[c];
			uint8_t env = io[base[c] + 2];
			if (c == 2 || !(env & 7) || !ch->env_timer || --ch->env_timer) continue;
			ch->env_timer = env & 7;
			if ((env & 8) && ch->volume < 15) ch->volume++;
			else if (!(env & 8) && ch->volume) ch->volume--;
		}
	}
	apu->step = (uint8_t)((apu->step + 1) & 7);
}
