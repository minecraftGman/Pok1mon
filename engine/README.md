# PS1 engine

Native PlayStation 1 program, built with [PSn00bSDK](https://github.com/Lameguy64/PSn00bSDK) (v0.24).
It contains **no Nintendo data**: at boot it reads the user's ROM from the disc as `\GAME.GB;1`.

## Current milestone (0): boot + ROM detection
Reads `GAME.GB`, verifies size and header checksum, identifies Red or Blue by header title, and shows
the result (red screen = Red, blue screen = Blue, amber = unsupported, purple = disc error).

## Layout
| File | Purpose |
|---|---|
| `src/gb_header.[ch]` | ROM header parsing. Pure C; unit-tested on the host (`tests/`). |
| `src/disc_read.[ch]` | Reads a whole file from the CD via libpsxcd. |
| `src/main.c` | Double-buffered display, text output, boot flow. |

## Building
CI does this automatically and the Rust builder embeds the result. Locally:

    export PSN00BSDK=~/psn00bsdk/PSn00bSDK-0.24-Linux
    ./build.sh          # produces build/engine.exe

Then `cargo build --release` in the repo root bundles `engine/build/engine.exe` into the builder.
To use an engine from another location: `PKMN_ENGINE_EXE=/path/engine.exe cargo build`.
