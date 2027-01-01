/* Shared between gb_emu.c (hardware) and gb_cpu.c (instructions). */
#ifndef GB_INTERNAL_H
#define GB_INTERNAL_H

#include "gb_emu.h"

/* State the CPU loop touches on nearly every instruction. On the PS1 it lives in the
 * 1 KiB scratchpad, which has no wait states; main RAM costs about five cycles a load.
 * There is one emulated machine, so one instance is enough. */
typedef struct {
	/* Host base pointer per 4 KiB page, already biased so that page[a >> 12][a] works.
	 * Null means the access needs gb_slow_read/gb_slow_write. */
	const uint8_t *rd[16];
	uint8_t       *wr[16];
	const uint8_t *pc_base; /* host pointer minus Game Boy address for the current code */
	uint32_t       target;  /* time of the next event */
	int32_t        cyc;     /* cycles left until target, when not held in a register */
	uint32_t       half;    /* bit 4: half carry of the last arithmetic result */
	uint32_t       sub;     /* 0x40 if the last arithmetic result was a subtraction */
	uint32_t       pixels[8]; /* scratch space for drawing the background */
#ifdef __mips__
	uint16_t       op[256]; /* handler offsets */
#else
	int32_t        op[256];
#endif
} GbHot;

#ifdef __mips__
#define HOT ((GbHot *)0x1F800000)
#else
extern GbHot gb_hot_state;
#define HOT (&gb_hot_state)
#endif

/* These read the current time as HOT->target - HOT->cyc. A write that brings an event
 * or interrupt closer ends the CPU's time slice by zeroing HOT->cyc. */
uint8_t gb_slow_read(GbEmu *gb, uint32_t addr);
void    gb_slow_write(GbEmu *gb, uint32_t addr, uint32_t value);

/* The CPU has just read LY in a loop that takes `period` cycles and will go round again.
 * Returns how many cycles it can skip, in whole turns, without passing the next line or the
 * next event. */
int32_t gb_ly_wait(const GbEmu *gb, int32_t period);

/* Fills the dispatch table. */
void gb_cpu_init(void);

/* Executes until HOT->cyc <= 0, HALT, EI, RETI or a fault. */
void gb_cpu_run(GbEmu *gb);

#endif
