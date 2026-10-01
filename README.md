# pkmn-ps1-builder

Native Rust/egui tool. You supply a Pokémon Red or Blue (UE) ROM; it verifies it
(size, header checksum, SHA-1) and builds a PS1 BIN/CUE containing your engine
(`ENGINE.EXE`), `SYSTEM.CNF`, and the ROM as `GAME.GB`. Red in -> Red disc, Blue in -> Blue disc.

    cargo run --release

Needs `mkpsxiso` (next to the app or on PATH) to emit BIN/CUE; without it, it stages
the files and writes `iso.xml` for you to run manually.

No Nintendo data is shipped in this repo. The engine reads `GAME.GB` from the disc at runtime.
