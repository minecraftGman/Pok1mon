//! Stages ROM + engine into a folder and (if mkpsxiso is available) builds a BIN/CUE.

use crate::rom::Version;
use std::{
    fs,
    path::{Path, PathBuf},
    process::Command,
};

pub struct BuildRequest {
    pub rom: Vec<u8>,
    pub version: Version,
    pub engine_exe: PathBuf,
    pub out_dir: PathBuf,
    pub mkpsxiso: Option<PathBuf>,
}

pub enum Outcome {
    Image(PathBuf),  // path to .cue
    Staged(PathBuf), // mkpsxiso missing; folder + iso.xml are ready
}

const SYSTEM_CNF: &str = "BOOT = cdrom:\\ENGINE.EXE;1\r\nTCB = 4\r\nEVENT = 10\r\nSTACK = 801FFFF0\r\n";

fn xml_esc(s: &str) -> String {
    s.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;").replace('"', "&quot;")
}

fn find_tool(explicit: &Option<PathBuf>) -> Option<PathBuf> {
    if let Some(p) = explicit {
        return p.exists().then(|| p.clone());
    }
    let name = if cfg!(windows) { "mkpsxiso.exe" } else { "mkpsxiso" };
    if let Ok(exe) = std::env::current_exe() {
        if let Some(dir) = exe.parent() {
            let p = dir.join(name);
            if p.exists() {
                return Some(p);
            }
        }
    }
    std::env::var_os("PATH")
        .and_then(|paths| std::env::split_paths(&paths).map(|d| d.join(name)).find(|p| p.exists()))
}

pub fn run(req: &BuildRequest, log: &mut dyn FnMut(String)) -> Result<Outcome, String> {
    let e = |ctx: &str, err: std::io::Error| format!("{ctx}: {err}");
    let stage = req.out_dir.join("stage");
    fs::create_dir_all(&stage).map_err(|x| e("create stage dir", x))?;

    log(format!("Staging {} ROM as GAME.GB", req.version.name()));
    fs::write(stage.join("GAME.GB"), &req.rom).map_err(|x| e("write GAME.GB", x))?;
    fs::copy(&req.engine_exe, stage.join("ENGINE.EXE")).map_err(|x| e("copy engine", x))?;
    fs::write(stage.join("SYSTEM.CNF"), SYSTEM_CNF).map_err(|x| e("write SYSTEM.CNF", x))?;

    let stage_abs = fs::canonicalize(&stage).map_err(|x| e("resolve stage", x))?;
    let out_abs = fs::canonicalize(&req.out_dir).map_err(|x| e("resolve out dir", x))?;
    let stem = match req.version {
        Version::Red => "pokemon_red_ps1",
        Version::Blue => "pokemon_blue_ps1",
    };
    let bin = out_abs.join(format!("{stem}.bin"));
    let cue = out_abs.join(format!("{stem}.cue"));
    let f = |n: &str| xml_esc(&stage_abs.join(n).to_string_lossy());

    let xml = format!(
        r#"<?xml version="1.0" encoding="UTF-8"?>
<iso_project image_name="{bin}" cue_sheet="{cue}">
  <track type="data">
    <identifiers system="PLAYSTATION" application="PLAYSTATION" volume="{vol}" volume_set="{vol}" publisher="" data_preparer="" copyright=""/>
    <directory_tree>
      <file name="SYSTEM.CNF" type="data" source="{cnf}"/>
      <file name="ENGINE.EXE" type="data" source="{exe}"/>
      <file name="GAME.GB" type="data" source="{gb}"/>
      <dummy sectors="1024"/>
    </directory_tree>
  </track>
</iso_project>
"#,
        bin = xml_esc(&bin.to_string_lossy()),
        cue = xml_esc(&cue.to_string_lossy()),
        vol = req.version.volume_label(),
        cnf = f("SYSTEM.CNF"),
        exe = f("ENGINE.EXE"),
        gb = f("GAME.GB"),
    );
    let xml_path = out_abs.join("iso.xml");
    fs::write(&xml_path, xml).map_err(|x| e("write iso.xml", x))?;
    log(format!("Wrote {}", xml_path.display()));

    let Some(tool) = find_tool(&req.mkpsxiso) else {
        log("mkpsxiso not found; staged files and iso.xml are ready.".into());
        log(format!("Run: mkpsxiso -y \"{}\"", xml_path.display()));
        return Ok(Outcome::Staged(out_abs));
    };

    log(format!("Running {}", tool.display()));
    let out = Command::new(&tool)
        .arg("-y")
        .arg(&xml_path)
        .output()
        .map_err(|x| e("launch mkpsxiso", x))?;
    for line in String::from_utf8_lossy(&out.stdout).lines().chain(String::from_utf8_lossy(&out.stderr).lines()) {
        if !line.trim().is_empty() {
            log(line.to_string());
        }
    }
    if !out.status.success() {
        return Err(format!("mkpsxiso exited with {}", out.status));
    }
    ensure_exists(&cue)?;
    log(format!("Done: {}", cue.display()));
    Ok(Outcome::Image(cue))
}

fn ensure_exists(p: &Path) -> Result<(), String> {
    p.exists().then_some(()).ok_or_else(|| format!("expected output missing: {}", p.display()))
}
