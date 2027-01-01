# PS1 engine

A Game Boy emulator for the PlayStation, built with
[PSn00bSDK](https://github.com/Lameguy64/PSn00bSDK) 0.24. It contains no Nintendo data: the builder adds
the user's ROM to the finished program (`src/pack.rs`).

## Building

    export PSN00BSDK=~/psn00bsdk/PSn00bSDK-0.24-Linux
    ./build.sh          # tests, then build/engine.exe

Then `cargo build --release` in the repository root puts `build/engine.exe` into the builder. To use
one from elsewhere: `PKMN_ENGINE_EXE=/path/engine.exe cargo build`. CI does all of this.

## Tests

    tests/run.sh            # unit tests, on the host
    tests/conformance.sh    # public Game Boy test ROMs, downloaded

The core passes blargg's `cpu_instrs`, `instr_timing` and `mem_timing`, 9 of the 12 `dmg_sound` tests
(the others cover the CPU touching wave RAM in the middle of a note), and draws `dmg-acid2` exactly.

## Source

| File | Purpose |
|---|---|
| `gb_cpu.c` | Instructions. |
| `gb_emu.c` | Memory map, MBC3, timers, interrupts, LCD, event scheduling. |
| `gb_apu.c` | Sound registers: lengths, envelopes, sweep. |
| `gb_internal.h` | What those share, including the state kept in the scratchpad. |
| `gb_header.c` | ROM header parsing. |
| `main.c` | Start-up, controller, frame pacing, crash reports. |
| `video.c` | Double buffering, scaling, colours, text. |
| `spu_out.c` | Plays the Game Boy channels on SPU voices. |
| `save_card.c` | Cartridge RAM on the memory card. |
| `irq.c` | Replacement for the SDK's interrupt dispatcher (see below). |
| `unpack.c` | Decompresses the ROM. |

The `gb_*` files and `unpack.c` are plain C and also run on the host.

## Starting without a loading screen

The BIOS reads the whole program, about half a megabyte with the packed ROM, while its logo is on
screen. The engine then unpacks the ROM, makes its sound samples and starts the memory card driver
*before* it first touches the display. The save itself is read in the background while the game's intro
plays; `before_sram` holds the game up only if it asks for the save sooner.

| Address | Contents |
|---|---|
| 0x80010000 | the unpacked ROM, 1 MiB |
| up to 0x80150000 | the packed ROM, as loaded; free afterwards |
| 0x80150000 | the engine (`CMakeLists.txt` moves the SDK's linker script there) |

## How it keeps up

The PS1 has about eight of its own cycles for each Game Boy cycle, no data cache and 4 KiB of
instruction cache.

- **Nothing is ticked per instruction.** Timer overflows, VBlank, STAT interrupts and the sound
  sequencer have absolute due times. The CPU runs to the earliest one, and LY, DIV and TIMA are worked
  out when read. HALT jumps straight to the next event, and so do
  loops that wait for a screen line.
- **The interpreter** is one function with all registers in host registers, computed jumps through a
  table in the scratchpad, and deliberately shared tails so that hot code stays in the cache.
- **Drawing** happens 8 pixels at a time in the PS1's own 4-bit texture format, tile by tile, from tiles
  decoded when they are written. It is done once per frame at VBlank, or in pieces when a register changes while
  the beam is on screen, so split-screen effects work. Unchanged frames are not redrawn.
- **The picture** is scaled to the Game Boy's proportions by the GPU, 2.5 times across and 1.5 down, as
  two big polygons blended together so that all pixels look the same size (`video.c`). An earlier version
  built it from narrow sprites. The GPU charges for every row of every primitive, so that took more than a
  frame, which halved the frame rate.
- **The CPU and GPU work in parallel**: one picture is drawn while the next is emulated, so the game may
  run one frame behind. Only when it falls further back do frames go undrawn: up to four in a row, so
  that game speed and music hold.

A program that keeps the Game Boy's CPU busy all the time runs at full speed and 60 frames per second in
DuckStation, whose GPU timing is based on measurements of the console, and in Beetle PSX with the PS1's
CPU slowed to 70%. Test drawing changes in DuckStation: other emulators charge much less for them.

## Things worth knowing

- **`_card_read()`/`_card_write()` events are withdrawn at the next vertical blank**, so polling once a
  frame misses them. `save_card.c` catches them with handlers.
- **PSn00bSDK 0.24's interrupt dispatcher breaks the BIOS memory card driver** by discarding
  controller-port interrupts that arrive while it handles another. `irq.c` replaces it.
- **`_card_clear()` halts on some OpenBIOS versions**, which emulators ship. `save_card.c` does the
  same thing with `_new_card()` and `_card_write()`.
- **SPU samples have no loop start flag** on purpose: that leaves the loop address register under
  software control, which is how voices change waveform without clicking.
