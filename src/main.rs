#![cfg_attr(all(not(debug_assertions), windows), windows_subsystem = "windows")]

mod build;
mod cdimage;
mod engine;
mod pack;
mod rom;

use eframe::egui::{self, Color32, RichText};
use std::{
    path::PathBuf,
    sync::mpsc::{channel, Receiver},
    thread,
};

enum Msg {
    Log(String),
    Done(Result<PathBuf, String>),
}

struct App {
    rom_path: Option<PathBuf>,
    rom: Vec<u8>,
    info: Option<rom::RomInfo>,
    engine_override: Option<PathBuf>, // developer option
    out_dir: Option<PathBuf>,
    /// Export the embedded PS-X program as a companion developer file.
    export_engine_exe: bool,
    license: Option<PathBuf>,
    log: Vec<String>,
    rx: Option<Receiver<Msg>>,
    status: Option<(bool, String)>, // (ok, text)
    finished: Option<PathBuf>,      // the .cue of the last successful build
}

impl Default for App {
    fn default() -> Self {
        Self {
            rom_path: None,
            rom: Vec::new(),
            info: None,
            engine_override: None,
            out_dir: None,
            export_engine_exe: false,
            license: None,
            log: Vec::new(),
            rx: None,
            status: None,
            finished: None,
        }
    }
}

impl App {
    fn load_rom(&mut self, path: PathBuf) {
        self.status = None;
        match std::fs::read(&path) {
            Ok(data) => {
                self.info = Some(rom::analyze(&data));
                self.rom = data;
                if self.out_dir.is_none() {
                    self.out_dir = path.parent().filter(|p| !p.as_os_str().is_empty()).map(PathBuf::from);
                }
                self.rom_path = Some(path);
            }
            Err(e) => {
                self.info = None;
                self.status = Some((false, format!("Could not read file: {e}")));
            }
        }
    }

    fn start_build(&mut self, ctx: &egui::Context) {
        let (Some(info), Some(out_dir)) = (&self.info, self.out_dir.clone()) else { return };
        let Some(version) = info.version else { return };
        let engine = match &self.engine_override {
            Some(p) => match std::fs::read(p) {
                Ok(b) => b,
                Err(e) => {
                    self.status = Some((false, format!("Could not read engine override: {e}")));
                    return;
                }
            },
            None => match engine::bundled() {
                Some(b) => b.to_vec(),
                None => return,
            },
        };
        let req = build::BuildRequest {
            rom: self.rom.clone(),
            version,
            engine,
            out_dir,
            license: self.license.clone(),
            export_engine_exe: self.export_engine_exe,
        };
        let (tx, rx) = channel();
        self.rx = Some(rx);
        self.log.clear();
        self.status = None;
        self.finished = None;
        let ctx = ctx.clone();
        thread::spawn(move || {
            let txl = tx.clone();
            let c2 = ctx.clone();
            let mut log = move |s: String| {
                let _ = txl.send(Msg::Log(s));
                c2.request_repaint();
            };
            let res = build::run(&req, &mut log);
            let _ = tx.send(Msg::Done(res));
            ctx.request_repaint();
        });
    }

    fn poll(&mut self) {
        let Some(rx) = &self.rx else { return };
        let mut finished = false;
        while let Ok(m) = rx.try_recv() {
            match m {
                Msg::Log(s) => self.log.push(s),
                Msg::Done(r) => {
                    finished = true;
                    self.status = Some(match r {
                        Ok(p) => {
                            let text = format!("Disc image ready: {}", p.display());
                            self.finished = Some(p);
                            (true, text)
                        }
                        Err(e) => (false, e),
                    });
                }
            }
        }
        if finished {
            self.rx = None;
        }
    }
}

fn path_label(ui: &mut egui::Ui, p: &Option<PathBuf>, empty: &str) {
    match p {
        Some(p) => ui.label(p.display().to_string()),
        None => ui.label(RichText::new(empty).weak()),
    };
}

fn show_in_folder(file: &std::path::Path) {
    use std::process::Command;
    let folder = file.parent().unwrap_or(file);
    // Nothing useful can be done if this fails: the path is on screen anyway.
    let _ = if cfg!(windows) {
        Command::new("explorer").arg(folder).spawn()
    } else if cfg!(target_os = "macos") {
        Command::new("open").arg(folder).spawn()
    } else {
        Command::new("xdg-open").arg(folder).spawn()
    };
}

impl eframe::App for App {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        if let Some(p) = ctx.input(|i| i.raw.dropped_files.iter().find_map(|f| f.path.clone())) {
            self.load_rom(p);
        }
        self.poll();
        let building = self.rx.is_some();

        egui::CentralPanel::default().show(ctx, |ui| {
            ui.heading("Pokémon Red/Blue to PlayStation builder");
            ui.label("Supply your own ROM. Red in, Red out. Blue in, Blue out.");
            ui.separator();

            ui.label(RichText::new("1. Game Boy ROM").strong());
            ui.horizontal(|ui| {
                if ui.button("Browse…").clicked() {
                    if let Some(p) = rfd::FileDialog::new()
                        .add_filter("Game Boy ROM", &["gb", "gbc"])
                        .pick_file()
                    {
                        self.load_rom(p);
                    }
                }
                path_label(ui, &self.rom_path, "or drop a .gb file on this window");
            });
            if let Some(info) = &self.info {
                ui.add_space(4.0);
                for c in &info.checks {
                    let (tag, col) = if c.ok { ("[ OK ]", Color32::from_rgb(80, 200, 120)) } else { ("[FAIL]", Color32::from_rgb(230, 90, 90)) };
                    ui.horizontal(|ui| {
                        ui.label(RichText::new(tag).color(col).monospace());
                        ui.label(format!("{}: {}", c.label, c.detail));
                    });
                }
                if !info.title.is_empty() {
                    ui.label(RichText::new(format!("Header title: {}   SHA-1: {}", info.title, info.sha1)).small().weak());
                }
                match info.version {
                    Some(v) => ui.label(RichText::new(format!("Detected: {}", v.name())).size(18.0).strong()),
                    None => ui.label(RichText::new("Unsupported ROM").size(18.0).color(Color32::from_rgb(230, 90, 90))),
                };
            }
            ui.separator();

            ui.label(RichText::new("2. Output folder").strong());
            ui.horizontal(|ui| {
                if ui.button("Browse…").clicked() {
                    self.out_dir = rfd::FileDialog::new().pick_folder().or(self.out_dir.take());
                }
                path_label(ui, &self.out_dir, "not set");
            });

            ui.checkbox(&mut self.export_engine_exe, "Also export the PS1 executable");
            ui.label(RichText::new("Writes pokemon_<color>_ps1_engine.exe beside the BIN/CUE: the game as a single PS1 program, for emulators that can run one directly. Not a Windows program.").small().weak());

            ui.collapsing("Advanced", |ui| {
                ui.horizontal(|ui| {
                    ui.label("Engine override (developers):");
                    if ui.button("Browse…").clicked() {
                        self.engine_override = rfd::FileDialog::new().pick_file().or(self.engine_override.take());
                    }
                    if self.engine_override.is_some() && ui.button("Clear").clicked() {
                        self.engine_override = None;
                    }
                });
                path_label(ui, &self.engine_override, "using the bundled engine");
                ui.horizontal(|ui| {
                    ui.label("PS1 licence file (optional):");
                    if ui.button("Browse…").clicked() {
                        self.license = rfd::FileDialog::new().pick_file().or(self.license.take());
                    }
                    if self.license.is_some() && ui.button("Clear").clicked() {
                        self.license = None;
                    }
                });
                path_label(ui, &self.license, "none: boots in emulators and modded consoles");
            });
            ui.separator();

            let have_engine = self.engine_override.is_some() || engine::bundled().is_some();
            let ready = self.info.as_ref().is_some_and(|i| i.buildable()) && have_engine && self.out_dir.is_some();
            if !have_engine {
                ui.label(RichText::new("This build has no bundled PS1 engine (developer build). Build ./engine first, or set an override under Advanced.").color(Color32::from_rgb(230, 170, 60)));
            }
            ui.horizontal(|ui| {
                if ui.add_enabled(ready && !building, egui::Button::new(RichText::new("Build disc image").size(16.0))).clicked() {
                    self.start_build(ctx);
                }
                if building {
                    ui.spinner();
                }
            });
            if let Some((ok, text)) = &self.status {
                let col = if *ok { Color32::from_rgb(80, 200, 120) } else { Color32::from_rgb(230, 90, 90) };
                ui.label(RichText::new(text).color(col));
            }
            if let Some(cue) = &self.finished {
                ui.horizontal(|ui| {
                    if ui.button("Show in folder").clicked() {
                        show_in_folder(cue);
                    }
                    ui.label(RichText::new("Open the .cue file in your emulator, or burn it.").small().weak());
                });
            }
            egui::ScrollArea::vertical().stick_to_bottom(true).max_height(160.0).show(ui, |ui| {
                for l in &self.log {
                    ui.label(RichText::new(l).monospace().small());
                }
            });
        });
    }
}

/// Headless mode: `pkmn-ps1-builder --cli <rom.gb> <output-dir> [--engine-exe]`.
/// Returns the process exit code.
fn cli(rom_path: &str, out_dir: &str, export_engine_exe: bool) -> i32 {
    let data = match std::fs::read(rom_path) {
        Ok(d) => d,
        Err(e) => {
            eprintln!("cannot read {rom_path}: {e}");
            return 1;
        }
    };
    let info = rom::analyze(&data);
    for c in &info.checks {
        println!("[{}] {}: {}", if c.ok { " ok " } else { "FAIL" }, c.label, c.detail);
    }
    let Some(version) = info.version.filter(|_| info.buildable()) else {
        eprintln!("unsupported ROM: need a US/EU Pokémon Red or Blue dump");
        return 2;
    };
    let Some(engine) = engine::bundled() else {
        eprintln!("this build has no bundled PS1 engine (see engine/README.md)");
        return 3;
    };
    println!("Detected {}", version.name());
    let req = build::BuildRequest {
        rom: data,
        version,
        engine: engine.to_vec(),
        out_dir: out_dir.into(),
        license: None,
        export_engine_exe,
    };
    match build::run(&req, &mut |l| println!("{l}")) {
        Ok(cue) => {
            println!("OK: {}", cue.display());
            0
        }
        Err(e) => {
            eprintln!("build failed: {e}");
            4
        }
    }
}

/// A Windows GUI program starts without a console, so --cli would print nothing. Use the
/// one it was started from.
#[cfg(windows)]
fn attach_console() {
    extern "system" {
        fn AttachConsole(process_id: u32) -> i32;
    }
    const ATTACH_PARENT_PROCESS: u32 = u32::MAX;
    // SAFETY: no preconditions; it fails harmlessly if there is no parent console.
    unsafe { AttachConsole(ATTACH_PARENT_PROCESS) };
}
#[cfg(not(windows))]
fn attach_console() {}

fn main() -> eframe::Result<()> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.first().map(String::as_str) == Some("--cli") {
        attach_console();
        let export_engine_exe = args.get(3).map(String::as_str) == Some("--engine-exe");
        if !(args.len() == 3 || (args.len() == 4 && export_engine_exe)) {
            eprintln!("usage: pkmn-ps1-builder --cli <rom.gb> <output-dir> [--engine-exe]");
            std::process::exit(64);
        }
        std::process::exit(cli(&args[1], &args[2], export_engine_exe));
    }

    let mut app = App::default();
    if let Some(path) = args.first() {
        app.load_rom(path.into()); // optional: preload a ROM given on the command line
    }

    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default().with_inner_size([640.0, 560.0]).with_drag_and_drop(true),
        ..Default::default()
    };
    eframe::run_native("Pokémon PS1 Builder", options, Box::new(|_cc| Box::new(app)))
}
