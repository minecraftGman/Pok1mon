# pkmn-ps1-builder

Native Rust/egui tool. The user supplies **only** a Pokémon Red or Blue (UE) ROM; the PS1 engine
(`engine/`, C + PSn00bSDK) is compiled by CI and embedded in the builder binary. The tool verifies
the ROM (size, header checksum, SHA-1) and writes a PlayStation **BIN/CUE** containing the engine
(`ENGINE.EXE`), `SYSTEM.CNF`, and the ROM as `GAME.GB`.
Red in -> `pokemon_red_ps1.bin/.cue`, Blue in -> `pokemon_blue_ps1.bin/.cue`. The PS1 engine runs the supplied ROM after validation: use the D-pad, Cross/Square for A, Circle/Triangle for B, and the normal Select/Start controls. The current runtime has gameplay video and input; audio, link cable, RTC, and persistent saves are still future work.

    ./engine/build.sh          # once: compile the PS1 engine (see engine/README.md)
    cargo run --release        # GUI; bundles engine/build/engine.exe

Headless: `pkmn-ps1-builder --cli rom.gb out_dir/ [--engine-exe]`. The optional `--engine-exe`
exports a companion PS-X executable next to the BIN/CUE; it is not a Windows application and still
requires the disc image to provide `GAME.GB`. Exit codes: 0 ok, 2 unsupported ROM, 3 no bundled
engine, 4 build failure. Passing a ROM path as the only argument preloads it in the GUI.

No external tools needed. `src/cdimage.rs` writes the disc itself: ISO9660 + CD-ROM XA,
MODE2/2352 sectors with EDC/ECC, directory records with XA attributes, path tables, CUE sheet.

## Licence area (optional)
Unmodded consoles check a licence region in the first 12 sectors. That data is Sony's and is not
included here. If you have a licence file (12 x 2336 = 28032 bytes) pick it under *Advanced*.
Without it the image runs on emulators and modded consoles.

## Layout of the image
| Sectors | Contents |
|---|---|
| 0-15 | system area (licence if supplied) |
| 16-17 | primary volume descriptor, terminator |
| 18-19 | path tables (L, M) |
| 20 | root directory |
| 21+ | ENGINE.EXE, GAME.GB, SYSTEM.CNF (name order), then 150 sectors of padding |

No Nintendo data is shipped in this repo. The engine reads `GAME.GB` from the disc at runtime.
