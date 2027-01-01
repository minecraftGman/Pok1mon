//! The PS1 engine (a PS-X EXE) compiled from ./engine and embedded at build time.

static ENGINE: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/engine.exe"));

/// The bundled engine, or None if this binary was built without one (developer builds).
pub fn bundled() -> Option<&'static [u8]> {
    (!ENGINE.is_empty()).then_some(ENGINE)
}

#[cfg(test)]
mod tests {
    /// The engine this build carries, if any, has to be one the builder can use.
    #[test]
    fn bundled_engine_accepts_a_rom() {
        if let Some(e) = super::bundled() {
            crate::pack::with_rom(e, &[0; 4096]).unwrap();
        }
    }
}
