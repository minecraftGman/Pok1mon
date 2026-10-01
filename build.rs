//! Cargo build script: embeds the compiled PS1 engine (engine/build/engine.exe, or the path in
//! $PKMN_ENGINE_EXE) into the builder binary so end users never have to supply it.

use std::{env, fs, path::PathBuf};

fn main() {
    let manifest = PathBuf::from(env::var_os("CARGO_MANIFEST_DIR").unwrap());
    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap()).join("engine.exe");

    println!("cargo:rerun-if-env-changed=PKMN_ENGINE_EXE");
    let src = env::var_os("PKMN_ENGINE_EXE")
        .map(PathBuf::from)
        .unwrap_or_else(|| manifest.join("engine/build/engine.exe"));
    println!("cargo:rerun-if-changed={}", src.display());

    match fs::read(&src) {
        Ok(bytes) if bytes.starts_with(b"PS-X EXE") => {
            fs::write(&out, bytes).unwrap();
        }
        _ => {
            fs::write(&out, b"").unwrap();
            println!(
                "cargo:warning=PS1 engine not found at {}; building without a bundled engine \
                 (build it first: see engine/README.md)",
                src.display()
            );
        }
    }
}
