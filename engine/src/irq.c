/* PSn00bSDK 0.24's interrupt dispatcher acknowledges every pending interrupt, including
 * ones that arrive while it is busy with another and that it has no handler for. The BIOS
 * drives the memory card with one controller-port interrupt per byte, handled before the
 * dispatcher runs; when such a byte lands during, say, a GPU interrupt, the SDK discards it
 * and the transfer dies. With the GPU in use every frame, that is every transfer.
 *
 * This dispatcher does the same job with the SDK's own callbacks, but leaves controller
 * port interrupts pending so that the BIOS gets to see them. */
#include "irq.h"

#include <hwregs_c.h>
#include <psxapi.h>
#include <psxetc.h>
#include <psxgpu.h>
#include <setjmp.h>

#define SIO0_BIT (1 << 7)

extern uint8_t _gp[];
static uint8_t isr_stack[4096] __attribute__((aligned(8)));

static void dispatch(void) {
	static int left_pending; /* this frame */
	uint16_t stat;
	while ((stat = IRQ_STAT & IRQ_MASK & ~SIO0_BIT) != 0) {
		int i;
		for (i = 0; stat; i++, stat >>= 1) {
			void (*callback)(void);
			if (!(stat & 1)) continue;
			IRQ_STAT = (uint16_t)~(1 << i);
			if (i == IRQ_VBLANK) left_pending = 0;
			callback = (void (*)(void))GetInterruptCallback((IRQ_Channel)i);
			if (callback) callback();
		}
	}
	/* Returning with one pending raises it again at once, for the BIOS. A transfer has
	 * at most 140 bytes per frame; far more than that is an interrupt nobody wants,
	 * which would otherwise be raised again forever. */
	if ((IRQ_STAT & IRQ_MASK & SIO0_BIT) && ++left_pending > 500) IRQ_STAT = (uint16_t)~SIO0_BIT;
	ReturnFromException();
}

static JumpBuffer hook;

void irq_init(void) {
	/* Mode 1 sets up the SDK's interrupt handling and leaves the picture alone. */
	ResetGraph(1);
	hook.ra = (uint32_t)dispatch;
	hook.sp = (uint32_t)&isr_stack[sizeof(isr_stack)];
	hook.gp = (uint32_t)_gp;
	EnterCriticalSection();
	HookEntryInt(&hook);
	ExitCriticalSection();
}
