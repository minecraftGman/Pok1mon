//! ROM identification. Red in => Red out, Blue in => Blue out.
//! Identification is by SHA-1 of the US/EU (UE) dumps, the same hashes pret/pokered verifies.

use sha1::{Digest, Sha1};

pub const ROM_SIZE: usize = 0x10_0000; // 1 MiB
pub const RED_SHA1: &str = "ea9bcae617fdf159b045185467ae58b2e4a48b9a";
pub const BLUE_SHA1: &str = "d7037c83e1ae5b39bde3c30787637ba1d4c48ce2";

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Version {
    Red,
    Blue,
}

impl Version {
    pub fn name(self) -> &'static str {
        match self {
            Version::Red => "Pokémon Red",
            Version::Blue => "Pokémon Blue",
        }
    }
    /// ISO9660 volume id (<=32 chars, A-Z0-9_)
    pub fn volume_label(self) -> &'static str {
        match self {
            Version::Red => "POKEMON_RED",
            Version::Blue => "POKEMON_BLUE",
        }
    }
    /// Name of the engine on the disc. It has to look like a Sony serial number: some
    /// emulators (Mednafen, Beetle PSX) take the region from it and refuse to boot a disc
    /// without one, and others use it to give each game its own memory card. No released
    /// game has these numbers. The engine's save files use them too (save_card.c).
    pub fn boot_file(self) -> &'static str {
        match self {
            Version::Red => "SLUS_999.01",
            Version::Blue => "SLUS_999.02",
        }
    }
}

pub struct Check {
    pub label: &'static str,
    pub ok: bool,
    pub detail: String,
}

pub struct RomInfo {
    pub title: String,
    pub sha1: String,
    pub version: Option<Version>,
    pub checks: Vec<Check>,
}

impl RomInfo {
    pub fn buildable(&self) -> bool {
        self.version.is_some() && self.checks.iter().all(|c| c.ok)
    }
}

fn header_checksum(rom: &[u8]) -> u8 {
    rom[0x134..=0x14C]
        .iter()
        .fold(0u8, |x, &b| x.wrapping_sub(b).wrapping_sub(1))
}

pub fn analyze(data: &[u8]) -> RomInfo {
    let mut checks = Vec::new();

    let size_ok = data.len() == ROM_SIZE;
    checks.push(Check {
        label: "Size is 1 MiB",
        ok: size_ok,
        detail: if size_ok {
            "1,048,576 bytes".into()
        } else if data.len() == ROM_SIZE + 512 {
            "has a 512-byte copier header; strip it first".into()
        } else {
            format!("{} bytes", data.len())
        },
    });

    if data.len() < 0x150 {
        return RomInfo { title: String::new(), sha1: String::new(), version: None, checks };
    }

    let title: String = data[0x134..0x143]
        .iter()
        .take_while(|&&b| b != 0)
        .map(|&b| b as char)
        .collect();

    let expected = data[0x14D];
    let actual = header_checksum(data);
    checks.push(Check {
        label: "Header checksum",
        ok: expected == actual,
        detail: format!("stored {expected:02X}, computed {actual:02X}"),
    });

    let sha1 = {
        let mut h = Sha1::new();
        h.update(data);
        h.finalize().iter().map(|b| format!("{b:02x}")).collect::<String>()
    };
    let version = match sha1.as_str() {
        RED_SHA1 => Some(Version::Red),
        BLUE_SHA1 => Some(Version::Blue),
        _ => None,
    };
    let detail = match version {
        Some(v) => format!("matches known {} dump", v.name()),
        None if title.starts_with("POKEMON") => {
            "title looks right but hash differs (hack, bad dump, or non-US region)".into()
        }
        None => "not a recognised Red/Blue dump".into(),
    };
    checks.push(Check { label: "Known good SHA-1", ok: version.is_some(), detail });

    RomInfo { title, sha1, version, checks }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn fake_rom() -> Vec<u8> {
        let mut r = vec![0u8; ROM_SIZE];
        r[0x134..0x134 + 11].copy_from_slice(b"POKEMON RED");
        r[0x14D] = header_checksum(&r);
        r
    }

    #[test]
    fn header_checksum_roundtrip() {
        let i = analyze(&fake_rom());
        assert!(i.checks[0].ok && i.checks[1].ok);
        assert_eq!(i.title, "POKEMON RED");
    }

    #[test]
    fn unknown_hash_not_buildable() {
        let i = analyze(&fake_rom());
        assert!(i.version.is_none() && !i.buildable());
    }

    #[test]
    fn copier_header_detected() {
        let i = analyze(&vec![0u8; ROM_SIZE + 512]);
        assert!(!i.checks[0].ok && i.checks[0].detail.contains("copier"));
    }
}
