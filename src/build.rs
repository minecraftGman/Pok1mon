//! Assembles the disc contents and writes BIN/CUE.

use crate::{cdimage, pack, rom::Version};
use std::{
    fs,
    path::PathBuf,
    time::{SystemTime, UNIX_EPOCH},
};

pub struct BuildRequest {
    pub rom: Vec<u8>,
    pub version: Version,
    /// PS-X EXE bytes (normally the bundled engine).
    pub engine: Vec<u8>,
    pub out_dir: PathBuf,
    pub license: Option<PathBuf>,
    /// Also write the PS-X EXE beside the generated BIN/CUE.
    pub export_engine_exe: bool,
}

fn system_cnf(boot_file: &str) -> String {
    format!("BOOT = cdrom:\\{boot_file};1\r\nTCB = 4\r\nEVENT = 10\r\nSTACK = 801FFFF0\r\n")
}

/// Returns the path of the written .cue file.
pub fn run(req: &BuildRequest, log: &mut dyn FnMut(String)) -> Result<PathBuf, String> {
    let io = |ctx: &str, e: std::io::Error| format!("{ctx}: {e}");

    let program = pack::with_rom(&req.engine, &req.rom)?;
    log(format!("Engine with {}: {} bytes", req.version.name(), program.len()));

    let license = match &req.license {
        Some(p) => {
            let l = fs::read(p).map_err(|e| io("read licence file", e))?;
            log(format!("Licence area: {} bytes", l.len()));
            Some(l)
        }
        None => {
            log("No licence file: image boots in emulators / modded consoles only.".into());
            None
        }
    };

    let disc = cdimage::Disc {
        system_id: "PLAYSTATION".into(),
        volume_id: req.version.volume_label().into(),
        files: vec![
            cdimage::DiscFile { name: "SYSTEM.CNF".into(), data: system_cnf(req.version.boot_file()).into_bytes() },
            cdimage::DiscFile { name: req.version.boot_file().into(), data: program.clone() },
        ],
        license,
        unix_time: SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0),
    };

    let (image, sectors) = cdimage::build(&disc)?;
    log(format!("Built {sectors} sectors ({} bytes, MODE2/2352)", image.len()));

    fs::create_dir_all(&req.out_dir).map_err(|e| io("create output dir", e))?;
    let stem = match req.version {
        Version::Red => "pokemon_red_ps1",
        Version::Blue => "pokemon_blue_ps1",
    };
    let bin_name = format!("{stem}.bin");
    let bin = req.out_dir.join(&bin_name);
    let cue = req.out_dir.join(format!("{stem}.cue"));
    fs::write(&bin, &image).map_err(|e| io("write .bin", e))?;
    fs::write(&cue, cdimage::cue_sheet(&bin_name)).map_err(|e| io("write .cue", e))?;
    if req.export_engine_exe {
        // This is a PS-X EXE, not a Windows executable. It contains the game too, so
        // emulators and loaders that accept such files can run it without the disc.
        let exe = req.out_dir.join(format!("{stem}_engine.exe"));
        fs::write(&exe, &program).map_err(|e| io("write PS-X .exe", e))?;
        log(format!("Wrote {} (PS1 program with the game in it)", exe.display()));
    }
    log(format!("Wrote {}", bin.display()));
    log(format!("Wrote {}", cue.display()));
    Ok(cue)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn writes_bin_and_cue() {
        let dir = std::env::temp_dir().join(format!("pkmn-ps1-test-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let req = BuildRequest {
            rom: vec![7u8; 0x10_0000],
            version: Version::Blue,
            engine: pack::fake_engine(),
            out_dir: dir.join("out"),
            license: None,
            export_engine_exe: true,
        };
        let cue = run(&req, &mut |_| {}).unwrap();
        let bin = fs::read(cue.with_file_name("pokemon_blue_ps1.bin")).unwrap();
        assert_eq!(bin.len() % 2352, 0);
        // The disc has to boot the file that is actually on it.
        let has = |s: &[u8]| bin.windows(s.len()).any(|w| w == s);
        assert!(has(b"BOOT = cdrom:\\SLUS_999.02;1\r\n"));
        assert!(has(b"\x0dSLUS_999.02;1"));
        assert!(fs::read_to_string(&cue).unwrap().contains("MODE2/2352"));
        let exe = fs::read(cue.with_file_name("pokemon_blue_ps1_engine.exe")).unwrap();
        assert!(exe.starts_with(b"PS-X EXE") && exe.len() > 4096);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn rejects_non_psx_exe() {
        let dir = std::env::temp_dir().join(format!("pkmn-ps1-test2-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let req = BuildRequest {
            rom: vec![0; 16],
            version: Version::Red,
            engine: b"MZ....".to_vec(),
            out_dir: dir.clone(),
            license: None,
            export_engine_exe: false,
        };
        assert!(run(&req, &mut |_| {}).is_err());
        let _ = fs::remove_dir_all(&dir);
    }
}
