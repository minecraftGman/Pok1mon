//! Assembles the disc contents and writes BIN/CUE.

use crate::{cdimage, rom::Version};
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

const SYSTEM_CNF: &str = "BOOT = cdrom:\\ENGINE.EXE;1\r\nTCB = 4\r\nEVENT = 10\r\nSTACK = 801FFFF0\r\n";

/// Returns the path of the written .cue file.
pub fn run(req: &BuildRequest, log: &mut dyn FnMut(String)) -> Result<PathBuf, String> {
    let io = |ctx: &str, e: std::io::Error| format!("{ctx}: {e}");

    let engine = req.engine.clone();
    if !engine.starts_with(b"PS-X EXE") {
        return Err("Engine is not a PS-X EXE (missing \"PS-X EXE\" header).".into());
    }
    log(format!("Engine: {} bytes", engine.len()));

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

    log(format!("Adding {} ROM as GAME.GB ({} bytes)", req.version.name(), req.rom.len()));
    let disc = cdimage::Disc {
        system_id: "PLAYSTATION".into(),
        volume_id: req.version.volume_label().into(),
        files: vec![
            cdimage::DiscFile { name: "SYSTEM.CNF".into(), data: SYSTEM_CNF.as_bytes().to_vec() },
            cdimage::DiscFile { name: "ENGINE.EXE".into(), data: engine },
            cdimage::DiscFile { name: "GAME.GB".into(), data: req.rom.clone() },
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
        // This is a PS-X EXE, not a Windows executable. It is useful for emulator
        // development and must be used with the disc image, which supplies GAME.GB.
        let exe = req.out_dir.join(format!("{stem}_engine.exe"));
        fs::write(&exe, &req.engine).map_err(|e| io("write PS-X .exe", e))?;
        log(format!("Wrote {} (PS-X EXE; requires the disc for GAME.GB)", exe.display()));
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
            engine: b"PS-X EXE-fake".to_vec(),
            out_dir: dir.join("out"),
            license: None,
            export_engine_exe: true,
        };
        let cue = run(&req, &mut |_| {}).unwrap();
        let bin = fs::read(cue.with_file_name("pokemon_blue_ps1.bin")).unwrap();
        assert_eq!(bin.len() % 2352, 0);
        assert!(fs::read_to_string(&cue).unwrap().contains("MODE2/2352"));
        assert_eq!(
            fs::read(cue.with_file_name("pokemon_blue_ps1_engine.exe")).unwrap(),
            b"PS-X EXE-fake"
        );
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
