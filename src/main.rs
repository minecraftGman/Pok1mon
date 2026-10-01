#![cfg_attr(all(not(debug_assertions), windows), windows_subsystem = "windows")]

mod build;
mod rom;

use eframe::egui::{self, Color32, RichText};
use std::{
    path::PathBuf,
    sync::mpsc::{channel, Receiver},
    thread,
};

enum Msg {
    Log(String),
    Done(Result<build::Outcome, String>),
}

struct App {
    rom_path: Option<PathBuf>,
    rom: Vec<u8>,
    info: Option<rom::RomInfo>,
    engine: Option<PathBuf>,
    out_dir: Option<PathBuf>,
    mkpsxiso: Option<PathBuf>,
    log: Vec<String>,
    rx: Option<Receiver<Msg>>,
    status: Option<(bool, String)>, // (ok, text)
}

impl Default for App {
    fn default() -> Self {
        let engine = std::env::current_exe()
            .ok()
            .and_then(|p| p.parent().map(|d| d.join("ENGINE.EXE")))
            .filter(|p| p.exists());
        Self {
            rom_path: None,
            rom: Vec::new(),
            info: None,
            engine,
            out_dir: None,
            mkpsxiso: None,
            log: Vec::new(),
            rx: None,
            status: None,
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
                self.rom_path = Some(path);
            }
            Err(e) => {
                self.info = None;
                self.status = Some((false, format!("Could not read file: {e}")));
            }
        }
    }

    fn start_build(&mut self, ctx: &egui::Context) {
        let (Some(info), Some(engine), Some(out_dir)) =
            (&self.info, self.engine.clone(), self.out_dir.clone())
        else {
            return;
        };
        let Some(version) = info.version else { return };
        let req = build::BuildRequest {
            rom: self.rom.clone(),
            version,
            engine_exe: engine,
            out_dir,
            mkpsxiso: self.mkpsxiso.clone(),
        };
        let (tx, rx) = channel();
        self.rx = Some(rx);
        self.log.clear();
        self.status = None;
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
                        Ok(build::Outcome::Image(p)) => (true, format!("Disc image ready: {}", p.display())),
                        Ok(build::Outcome::Staged(p)) => (
                            true,
                            format!("Staged in {} (install mkpsxiso to produce BIN/CUE)", p.display()),
                        ),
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

impl eframe::App for App {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        if let Some(p) = ctx.input(|i| i.raw.dropped_files.iter().find_map(|f| f.path.clone())) {
            self.load_rom(p);
        }
        self.poll();
        let building = self.rx.is_some();

        egui::CentralPanel::default().show(ctx, |ui| {
            ui.heading("Pokémon Red/Blue → PlayStation builder");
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
                match info.version {
                    Some(v) => ui.label(RichText::new(format!("Detected: {}", v.name())).size(18.0).strong()),
                    None => ui.label(RichText::new("Unsupported ROM").size(18.0).color(Color32::from_rgb(230, 90, 90))),
                };
            }
            ui.separator();

            ui.label(RichText::new("2. PS1 engine (ENGINE.EXE)").strong());
            ui.horizontal(|ui| {
                if ui.button("Browse…").clicked() {
                    self.engine = rfd::FileDialog::new().add_filter("PS-X EXE", &["exe", "EXE"]).pick_file().or(self.engine.take());
                }
                path_label(ui, &self.engine, "not set");
            });

            ui.label(RichText::new("3. Output folder").strong());
            ui.horizontal(|ui| {
                if ui.button("Browse…").clicked() {
                    self.out_dir = rfd::FileDialog::new().pick_folder().or(self.out_dir.take());
                }
                path_label(ui, &self.out_dir, "not set");
            });

            ui.collapsing("Advanced", |ui| {
                ui.horizontal(|ui| {
                    ui.label("mkpsxiso:");
                    if ui.button("Browse…").clicked() {
                        self.mkpsxiso = rfd::FileDialog::new().pick_file().or(self.mkpsxiso.take());
                    }
                    path_label(ui, &self.mkpsxiso, "auto-detect (next to this app, then PATH)");
                });
            });
            ui.separator();

            let ready = self.info.as_ref().is_some_and(|i| i.buildable()) && self.engine.is_some() && self.out_dir.is_some();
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
            egui::ScrollArea::vertical().stick_to_bottom(true).max_height(160.0).show(ui, |ui| {
                for l in &self.log {
                    ui.label(RichText::new(l).monospace().small());
                }
            });
        });
    }
}

fn main() -> eframe::Result<()> {
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default().with_inner_size([640.0, 560.0]).with_drag_and_drop(true),
        ..Default::default()
    };
    eframe::run_native("Pokémon PS1 Builder", options, Box::new(|_cc| Box::<App>::default()))
}
