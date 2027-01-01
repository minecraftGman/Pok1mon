# pkmn-ps1-builder

Turns your own Pokémon Red or Blue ROM into a PlayStation disc image that plays it.

The builder is a Rust/egui desktop program. It checks the ROM (size, header checksum, SHA-1) and
writes a **BIN/CUE** with one program on it: the PS1 engine in `engine/`, a Game Boy emulator written
in C for the PS1, with the ROM packed inside. The console loads it behind its own logo, so there is no
loading screen. Nothing from Nintendo or Sony is included in this repository.

What works: full-speed video, all four sound channels, saving to memory card, controller input.
What does not: the link cable (trading and battling), because there is no second Game Boy.

## Playing

| PlayStation | Game Boy |
|---|---|
| D-pad | D-pad |
| Cross or Square | A |
| Circle or Triangle | B |
| Start, Select | Start, Select |

**Saving:** save from the game's own menu as usual, with a memory card in slot 1. "SAVING..." appears
in the corner; wait for "SAVED" before switching off. The save takes 4 blocks and shows up in the
console's card manager as "Pokemon Red" or "Pokemon Blue". If there is a problem with the card, a
notice says so shortly after the start and the game carries on without saving. It never formats a card or overwrites
another save.

## Building

You need [Rust](https://rustup.rs). `engine/build/engine.exe` (the PS1 program) has to exist first:
either build it (see [engine/README.md](engine/README.md)) or take it from the `engine-exe` artifact
of a CI run.

    cargo run --release

Without an engine the builder still compiles, with a warning, but cannot make discs.

Headless: `pkmn-ps1-builder --cli rom.gb out_dir/ [--engine-exe]`. `--engine-exe` also writes the
program by itself next to the BIN/CUE, for emulators that can run one without a disc. Exit codes: 0 ok,
1 unreadable file, 2 unsupported ROM, 3 no bundled engine, 4 build failure, 64 wrong arguments.
A ROM path as the only argument preloads it in the window.

## Where the disc runs

In emulators and on consoles that can boot copied discs. Unmodified consoles check a licence region
in the first 12 sectors. That data is Sony's and is not included; if you have a licence file
(12 x 2336 = 28032 bytes), choose it under *Advanced*.

`src/cdimage.rs` writes the image itself: ISO9660 + CD-ROM XA, MODE2/2352 sectors with EDC/ECC.

| Sectors | Contents |
|---|---|
| 0-15 | system area (licence if supplied) |
| 16-17 | primary volume descriptor, terminator |
| 18-19 | path tables |
| 20 | root directory |
| 21+ | SLUS_999.01 (engine and game; .02 for Blue), SYSTEM.CNF, 150 sectors of padding |

The program is named like a serial number because some emulators, Mednafen and Beetle PSX among them,
will not boot a disc without one. No released game has these numbers.
