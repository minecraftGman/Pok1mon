//! The PS1 engine (a PS-X EXE) compiled from ./engine and embedded at build time.

static ENGINE: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/engine.exe"));

/// The bundled engine, or None if this binary was built without one (developer builds).
pub fn bundled() -> Option<&'static [u8]> {
    (!ENGINE.is_empty()).then_some(ENGINE)
}
