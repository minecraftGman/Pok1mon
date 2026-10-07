# PS1 engine

Native PlayStation 1 program, built with [PSn00bSDK](https://github.com/Lameguy64/PSn00bSDK) (v0.24).
It contains **no Nintendo data**: at boot it reads the user's ROM from the disc as `\GAME.GB;1`.

## Current milestone (1): playable DMG runtime
Reads `GAME.GB`, verifies size and header checksum, then runs the supplied Red or Blue ROM through a
native DMG Game Boy runtime. The runtime implements the LR35902 CPU, MBC3 ROM/RAM banking, LCD tile,
window, sprite rendering, timer and interrupt hardware, and digital controller input. It presents the
160x144 DMG frame as a 320x240 PS1 texture. Cross (or Square) is A, Circle (or Triangle) is B, and the
D-pad, Select, and Start map directly to their Game Boy counterparts. Audio, link cable support, RTC,
and persistent cartridge saves are not yet implemented.

If validation fails, the original diagnostics remain: red/blue startup identifies the accepted ROM,
amber marks an unsupported ROM, and purple marks a disc error.

## Layout
| File | Purpose |
|---|---|
| `src/gb_header.[ch]` | ROM header parsing. Pure C; unit-tested on the host (`tests/`). |
| `src/gb_emu.[ch]` | Host-testable DMG CPU, mapper, timer, display, and input runtime. |
| `src/disc_read.[ch]` | Reads a whole file from the CD via libpsxcd. |
| `src/main.c` | PS1 controller, double-buffered display, boot flow, and DMG framebuffer presentation. |

## Building
CI does this automatically and the Rust builder embeds the result. Locally:

    export PSN00BSDK=~/psn00bsdk/PSn00bSDK-0.24-Linux
    ./build.sh          # produces build/engine.exe

Then `cargo build --release` in the repo root bundles `engine/build/engine.exe` into the builder.
To use an engine from another location: `PKMN_ENGINE_EXE=/path/engine.exe cargo build`.

## Performance readout

Press **L1 + R1** together while the game is running to toggle a one-line HUD:

`VB n ST nnnnn ID nnn RD n`

- `VB` – display refreshes the previous frame took (2 = locked 30 FPS, 3 = 20, 4 = 15).
- `ST` – Game Boy instructions interpreted that frame.
- `ID` – percentage of the frame the Game Boy CPU was idle: in HALT, or spinning in a polling loop that the core proved repeats identically and skipped.
- `RD` – 1 if the picture was re-rendered and uploaded, 0 if the previous frame was reused.

Frames are presented on a fixed 30 Hz grid; a frame that takes longer than two refreshes drops to the next grid step.
