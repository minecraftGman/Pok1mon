#ifndef IRQ_H
#define IRQ_H

/* Sets up interrupts, with a replacement for the SDK's dispatcher. Call this first. Does not
 * disturb what is on screen. */
void irq_init(void);

#endif
