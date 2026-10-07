/* Compact DMG Game Boy runtime used by the PS1 engine.  It executes the ROM supplied
 * by the user at runtime; no game data is compiled into the engine. */
#ifndef GB_EMU_H
#define GB_EMU_H

#include <stddef.h>
#include <stdint.h>

#define GB_SCREEN_W 160
#define GB_SCREEN_H 144

/* Buttons use the DMG joypad layout. */
enum {
	GB_BTN_RIGHT  = 0x01,
	GB_BTN_LEFT   = 0x02,
	GB_BTN_UP     = 0x04,
	GB_BTN_DOWN   = 0x08,
	GB_BTN_A      = 0x10,
	GB_BTN_B      = 0x20,
	GB_BTN_SELECT = 0x40,
	GB_BTN_START  = 0x80
};

#define GB_TRACE_LEN 8

typedef struct {
	uint16_t pc, sp, af, bc, de, hl, stack_word;
	uint8_t opcode, bank;
} GbTrace;

typedef struct {
	const uint8_t *rom;
	size_t rom_size;
	uint8_t vram[0x2000];
	uint8_t eram[0x8000]; /* 4 x 8 KiB MBC3 RAM banks */
	uint8_t wram[0x2000];
	uint8_t oam[0xA0];
	uint8_t io[0x80];
	uint8_t hram[0x7F];
	/* 16-bit pairs alias their 8-bit halves (both targets are little-endian):
	 * reg[] = C,B,E,D,L,H,F,A.  Byte access is then a single load/store. */
	union {
		struct { uint16_t bc, de, hl, af; };
		uint8_t reg[8];
	};
	uint16_t sp, pc;
	uint16_t div_counter;
	uint16_t timer_counter;
	uint16_t ppu_counter;
	uint8_t rom_bank;
	uint8_t ram_bank;
	uint8_t ram_enabled;
	uint8_t ime;
	uint8_t ime_delay;
	uint8_t halted;
	uint8_t buttons;
	uint8_t previous_buttons;
	uint8_t stat_line;
	uint8_t fault;
	uint8_t fault_opcode;
	uint16_t fault_pc;
	/* Minimal control-flow trace retained for the PS1-side startup diagnostic.
	 * RST $38 is a legal instruction, so it needs explicit provenance rather
	 * than being reported as an invalid opcode. */
	uint16_t last_pc;
	uint8_t last_opcode;
	/* Capture the predecessor of the first instruction fetched at $0038. This
	 * distinguishes a direct jump/call/return from an explicit RST $38. */
	uint8_t vector38_entry_seen;
	uint16_t vector38_entry_prev_pc;
	uint8_t vector38_entry_prev_opcode;
	/* Retain the earliest RST $38 separately: a vector containing $FF will
	 * recurse and otherwise overwrite the evidence of how execution entered it. */
	uint8_t rst38_first_seen;
	uint16_t rst38_first_source_pc;
	uint16_t rst38_first_return_pc;
	/* Keep the latest event as well for diagnosing a non-recursive handler. */
	uint16_t rst38_source_pc;
	uint16_t rst38_return_pc;
	uint16_t rst38_count;
	/* Pre-instruction snapshots, frozen on the first $FF opcode. Emulation
	 * continues unchanged; later recursive RSTs cannot erase the lead-in. */
	GbTrace trace[GB_TRACE_LEN];
	uint8_t trace_next, trace_count, trace_frozen;
	uint8_t trace_enabled; /* Host diagnostics default on; PS1 release disables it. */
	/* Performance state.  rpage/wpage map each 256-byte page of the 64 KiB address
	 * space straight to host memory (NULL = take the slow, fully-checked path), so
	 * the common ROM/WRAM/VRAM access is one table lookup instead of a compare chain. */
	const uint8_t *rpage[256];
	uint8_t *wpage[256];
	/* Lazy timing: CPU cycles are accumulated and the timer/PPU only caught up
	 * (flush_time) when an event is due or a time-dependent register is accessed. */
	int32_t acc_cycles;  /* executed but not yet applied to timer/PPU */
	int32_t next_event;  /* cycles until the next timer overflow / PPU transition */
	/* Idle-loop detector (see loop_check): counters that must not move across one
	 * loop iteration for it to be provably repeatable. */
	uint32_t mem_changes;  /* bytes of RAM/VRAM/OAM/IO/MBC state actually modified */
	uint32_t time_reads;   /* accesses to DIV/TIMA/TAC/STAT/LY/LCDC... (time-dependent) */
	uint32_t int_count;    /* interrupts serviced */
	uint32_t halt_count;   /* HALT idle batches */
	uint32_t cyc_total;    /* CPU cycles executed so far */
	uint32_t cyc_step;     /* cyc_total at the start of the current instruction */
	int32_t idle_period;   /* set by loop_check: cycles in one provably repeatable iteration */
	uint8_t idle_if;       /* IF as seen by loop_check, to detect an event landing on the loop boundary */
	struct GbLoopCp {
		uint16_t pc, af, bc, de, hl, sp;
		uint8_t valid, ime, iflag, joyp;
		uint32_t changes, treads, ints, halts, cyc;
	} loop_cp[4];
	uint8_t ppu_dirty;    /* STAT/LY/LYC/LCDC changed: re-evaluate the STAT line next tick. */
	uint8_t video_dirty;  /* VRAM/OAM/LCD registers changed since the last render. */
	/* Background-layer cache: the whole 256x256 BG image with the palette applied,
	 * kept up to date per 8x8 cell, so scrolling only has to copy rows out of it. */
	uint16_t bg_cache[256 * 256] __attribute__((aligned(4)));
	uint8_t bg_cell_dirty[1024];
	uint8_t bg_tile_dirty[384];  /* tile-data entries written since the last refresh */
	uint8_t bg_any_tile_dirty, bg_all_dirty;
	uint8_t bg_cached_map, bg_cached_base, bg_cached_bgp; /* what bg_cache currently holds */
	uint8_t frame_changed;/* pixels[] was re-rendered; the frontend clears it after upload. */
	/* Profiling for the on-screen HUD: work done by the last gb_emu_run_frame(). */
	uint32_t frame_steps;      /* CPU instructions interpreted */
	uint32_t frame_idle_cycles;/* cycles fast-forwarded while HALTed */
	uint16_t pixels[GB_SCREEN_W * GB_SCREEN_H] __attribute__((aligned(4)));
} GbEmu;

/* Initialises a DMG compatible machine after the real boot ROM has handed control
 * to cartridge address 0x0100. Returns 0 when the supplied ROM cannot be executed. */
int gb_emu_init(GbEmu *gb, const uint8_t *rom, size_t rom_size);

/* Runs one Game Boy frame (70,224 CPU cycles) and returns a 160x144 PS1
 * BGR555 framebuffer.  The fixed cycle budget deliberately advances startup
 * code even while the Game Boy LCD is disabled, because that hardware state
 * produces no VBlank interrupt. */
/* Host/test code that edits vram, oam or io[] directly (bypassing the CPU's write
 * path) must call this so the renderer and its caches notice. */
void gb_emu_invalidate_video(GbEmu *gb);
const uint16_t *gb_emu_run_frame(GbEmu *gb, uint8_t buttons);

#endif
