//! Setup.exe: instala The Hunter's Dream a partir de la copia propia del jugador (docs/INSTALL.md).
#![cfg_attr(windows, windows_subsystem = "windows")]

#[cfg(not(windows))]
fn main() {
    eprintln!("Setup.exe es para Windows; en Linux están los binarios check y pack");
}

#[cfg(windows)]
fn main() -> eframe::Result<()> {
    win::main()
}

#[cfg(windows)]
mod win {
    use eframe::egui::{self, Color32, RichText};
    use std::path::{Path, PathBuf};
    use std::sync::{Arc, Mutex};
    use thd::check::{self, Eboot};
    use thd::install::{self, Plan, Progress, Shared};
    use thd::{uninstall, update};

    const BBNATIVE: &[u8] = include_bytes!("../payload/bbnative.exe");
    const BBFXC: &[u8] = include_bytes!("../payload/bbfxc.exe");
    const VERSION: &str = env!("CARGO_PKG_VERSION");
    const APP: &str = "The Hunter's Dream";
    const REG_KEY: &str = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\TheHuntersDream";

    // Paleta: oscura y sobria, con el dorado de las lámparas solo en la acción principal y el foco.
    const BG: Color32 = Color32::from_rgb(19, 19, 23);
    const SURFACE: Color32 = Color32::from_rgb(29, 29, 35);
    const SURFACE_HI: Color32 = Color32::from_rgb(37, 36, 44);
    const LINE: Color32 = Color32::from_rgb(54, 53, 62);
    const INK: Color32 = Color32::from_rgb(234, 231, 226);
    const DIM: Color32 = Color32::from_rgb(163, 160, 168);
    const ACCENT: Color32 = Color32::from_rgb(204, 168, 98);
    const ACCENT_INK: Color32 = Color32::from_rgb(30, 23, 12);
    const OK: Color32 = Color32::from_rgb(132, 198, 136);
    const WARN: Color32 = Color32::from_rgb(226, 182, 96);
    const BAD: Color32 = Color32::from_rgb(236, 124, 112);

    #[derive(PartialEq, Clone, Copy)]
    enum Page { Setup, Installed, Offer, Work, Done }

    /// Qué se está haciendo en la página de trabajo. Las dos partes de actualizar son dos programas: el Setup.exe instalado
    /// baja el nuevo (Fetch), y el nuevo cambia el programa (Apply); `reopen`, si al acabar abre el juego solo.
    #[derive(PartialEq, Clone)]
    enum Job { Install, Fetch(PathBuf), Apply { dir: PathBuf, reopen: bool } }

    impl Job {
        fn updating(&self) -> Option<&Path> {
            match self { Job::Install => None, Job::Fetch(dir) | Job::Apply { dir, .. } => Some(dir) }
        }
    }

    #[derive(PartialEq, Clone, Copy)]
    enum Slot { Game, Patch, Dlc }

    struct App {
        page: Page,
        game: String,
        game_check: Option<check::Game>,
        patch: String,
        patch_check: Option<Eboot>,
        dlc: String,
        dlc_found: Option<(Vec<check::Dlc>, Vec<String>)>,
        target: String,
        desktop: bool,
        start_menu: bool,
        progress: Option<Shared>,
        uninstall: Option<Uninstall>,
        notice: Option<String>,
        details: bool,
        job: Job,
        installed: Option<(PathBuf, String)>,
        offer: String,
    }

    struct Uninstall { dir: PathBuf, keep: bool, result: Option<Result<uninstall::Removed, Vec<String>>> }

    impl Uninstall {
        fn new(dir: PathBuf) -> Self { Uninstall { dir, keep: true, result: None } }

        /// Borra, y si este programa es el instalado, lo deja apuntado para cuando se cierre la ventana (main).
        fn run(&mut self) {
            let me = std::env::current_exe().unwrap_or_default();
            let r = uninstall::remove(&self.dir, &me, self.keep, &|dir| uninstall::unregister(REG_KEY, dir));
            if r.as_ref().is_ok_and(|r| r.me_left) { *ERASE.lock().unwrap() = Some(me); }
            self.result = Some(r);
        }
    }

    static ERASE: Mutex<Option<PathBuf>> = Mutex::new(None);

    /// Lo que dice una fila: el texto y su color.
    struct Status { text: String, color: Color32 }

    /// Una carpeta de usuario de Windows (Personal = Documentos, Desktop…) donde esté de verdad, también en OneDrive.
    fn shell_folder(name: &str, fallback: &str) -> PathBuf {
        let hkcu = winreg::RegKey::predef(winreg::enums::HKEY_CURRENT_USER);
        hkcu.open_subkey(r"Software\Microsoft\Windows\CurrentVersion\Explorer\Shell Folders")
            .and_then(|k| k.get_value::<String, _>(name))
            .map(PathBuf::from)
            .unwrap_or_else(|_| PathBuf::from(std::env::var("USERPROFILE").unwrap_or_else(|_| "C:\\".into())).join(fallback))
    }

    /// La carpeta del port siempre es una «The Hunter's Dream» propia: elegir Documentos o D:\Juegos no instala
    /// suelto entre otros archivos (y la desinstalación no toca nada ajeno).
    fn own_folder(dir: &str) -> String {
        let d = dir.trim().trim_end_matches(['\\', '/']);
        if d.is_empty() || Path::new(d).file_name().is_some_and(|n| n.to_string_lossy().eq_ignore_ascii_case(APP)) {
            d.to_string()
        } else {
            Path::new(d).join(APP).display().to_string()
        }
    }

    fn default_target() -> String {
        shell_folder("Personal", "Documents").join(APP).display().to_string()
    }

    fn pick_folder(current: &str) -> Option<String> {
        let mut d = rfd::FileDialog::new();
        if !current.is_empty() && Path::new(current).exists() {
            d = d.set_directory(current);
        }
        d.pick_folder().map(|p| p.display().to_string())
    }

    /// Qué es lo que se ha soltado en la ventana. Un archivo cuenta como su carpeta (eboot.bin, un .pkg…). Una
    /// carpeta con el juego entero es el juego aunque su ficha diga «actualización» (los volcados con la 1.09 ya
    /// dentro); una actualización aparte solo se reconoce cuando ya hay un juego elegido.
    fn classify(p: &Path, have_game: bool) -> Option<(Slot, PathBuf)> {
        let dir = if p.is_file() { p.parent()?.to_path_buf() } else { p.to_path_buf() };
        let category = check::folder_category(&dir);
        let full = dir.join("dvdroot_ps4").is_dir() && dir.join("sce_module").is_dir();
        if category.as_deref() == Some("gd") || (full && !have_game) {
            return Some((Slot::Game, dir));
        }
        if dir.join("eboot.bin").is_file() {
            return Some((if have_game { Slot::Patch } else { Slot::Game }, dir));
        }
        let pkg = std::fs::read_dir(&dir).ok()?.flatten().any(|e| e.path().extension().is_some_and(|x| x.eq_ignore_ascii_case("pkg")));
        pkg.then_some((Slot::Dlc, dir))
    }

    /// Segoe UI de Windows si está: la letra del sistema, en dos pesos.
    fn fonts(ctx: &egui::Context) {
        let dir = Path::new(&std::env::var("WINDIR").unwrap_or_else(|_| "C:\\Windows".into())).join("Fonts");
        let (Ok(regular), Ok(semi)) = (std::fs::read(dir.join("segoeui.ttf")), std::fs::read(dir.join("seguisb.ttf"))) else { return };
        let mut f = egui::FontDefinitions::default();
        f.font_data.insert("segoe".into(), egui::FontData::from_owned(regular));
        f.font_data.insert("segoe-semi".into(), egui::FontData::from_owned(semi));
        f.families.get_mut(&egui::FontFamily::Proportional).unwrap().insert(0, "segoe".into());
        let mut semi_family = vec!["segoe-semi".to_string()];
        semi_family.extend(f.families[&egui::FontFamily::Proportional].iter().cloned());
        f.families.insert(egui::FontFamily::Name("semi".into()), semi_family);
        ctx.set_fonts(f);
    }

    fn semi() -> egui::FontFamily { egui::FontFamily::Name("semi".into()) }

    fn strong(text: impl Into<String>, size: f32) -> RichText {
        RichText::new(text).family(semi()).size(size).color(INK)
    }

    /// Con el teclado, un borde claro dice qué botón está elegido.
    fn pressed(ui: &egui::Ui, r: egui::Response) -> bool {
        if r.has_focus() {
            ui.painter().rect_stroke(r.rect.expand(2.0), egui::Rounding::same(8.0), egui::Stroke::new(2.0_f32, INK));
        }
        r.clicked()
    }

    fn primary(ui: &mut egui::Ui, enabled: bool, label: &str, width: f32) -> bool {
        let text = RichText::new(label).family(semi()).size(15.0).color(if enabled { ACCENT_INK } else { DIM });
        let b = egui::Button::new(text).fill(if enabled { ACCENT } else { SURFACE_HI }).stroke(if enabled { egui::Stroke::NONE } else { egui::Stroke::new(1.0_f32, LINE) }).rounding(egui::Rounding::same(6.0)).min_size(egui::vec2(width, 38.0));
        let r = ui.add_enabled(enabled, b);
        pressed(ui, r)
    }

    fn secondary(ui: &mut egui::Ui, label: &str, width: f32) -> bool {
        let b = egui::Button::new(RichText::new(label).size(14.0).color(INK)).fill(SURFACE_HI).stroke(egui::Stroke::new(1.0_f32, LINE)).rounding(egui::Rounding::same(6.0)).min_size(egui::vec2(width, 32.0));
        let r = ui.add(b);
        pressed(ui, r)
    }

    impl App {
        fn new(cc: &eframe::CreationContext) -> Self {
            fonts(&cc.egui_ctx);
            let mut style = (*cc.egui_ctx.style()).clone();
            let mut v = egui::Visuals::dark();
            v.panel_fill = BG;
            v.window_fill = SURFACE;
            v.extreme_bg_color = SURFACE;
            v.override_text_color = Some(INK);
            v.selection.bg_fill = ACCENT.linear_multiply(0.45);
            v.selection.stroke = egui::Stroke::new(1.0_f32, ACCENT);
            v.hyperlink_color = ACCENT;
            v.widgets.inactive.bg_fill = SURFACE_HI;
            v.widgets.inactive.weak_bg_fill = SURFACE_HI;
            v.widgets.hovered.weak_bg_fill = Color32::from_rgb(48, 47, 56);
            v.widgets.hovered.bg_stroke = egui::Stroke::new(1.0_f32, ACCENT.linear_multiply(0.7));
            v.widgets.active.weak_bg_fill = Color32::from_rgb(56, 54, 64);
            style.visuals = v;
            style.spacing.item_spacing = egui::vec2(8.0, 6.0);
            style.spacing.button_padding = egui::vec2(14.0, 6.0);
            style.spacing.interact_size.y = 28.0;
            for (t, f) in style.text_styles.iter_mut() {
                f.size = match t {
                    egui::TextStyle::Heading => 22.0,
                    egui::TextStyle::Small => 12.5,
                    egui::TextStyle::Button => 14.0,
                    _ => 14.0,
                };
            }
            cc.egui_ctx.set_style(style);
            let args: Vec<String> = std::env::args().collect();
            let uninstall = (args.get(1).map(String::as_str) == Some("--uninstall")).then(|| Uninstall::new(own_dir()));
            let mut app = App {
                page: Page::Setup,
                game: String::new(),
                game_check: None,
                patch: String::new(),
                patch_check: None,
                dlc: String::new(),
                dlc_found: None,
                target: default_target(),
                desktop: true,
                start_menu: true,
                progress: None,
                uninstall,
                notice: None,
                details: false,
                job: Job::Install,
                installed: None,
                offer: String::new(),
            };
            match args.get(1).map(String::as_str) {
                Some("--update") => app.start_update(Job::Fetch(own_dir()), &cc.egui_ctx),
                Some("--offer") if args.len() > 2 => {  // lo abre el juego antes de cargarse, si hay una versión nueva (#124)
                    app.offer = args[2].clone();
                    app.page = Page::Offer;
                }
                Some("--apply") if args.len() > 4 && args[3] == "--shaders-from" => {  // pruebas, como en --auto
                    *SHADERS_FROM.lock().unwrap() = Some(PathBuf::from(&args[4]));
                    app.start_update(Job::Apply { dir: PathBuf::from(&args[2]), reopen: false }, &cc.egui_ctx);
                }
                Some("--apply") if args.len() > 2 => app.start_update(Job::Apply { dir: PathBuf::from(&args[2]), reopen: true }, &cc.egui_ctx),
                None => {
                    app.installed = installed();
                    if let Some((dir, _)) = &app.installed {
                        app.target = dir.display().to_string();
                        app.page = Page::Installed;
                    }
                }
                _ => {}
            }
            // --preview JUEGO [DLC] [work|done]: rellena la ventana, solo para hacerle capturas en las pruebas
            if args.get(1).map(String::as_str) == Some("--preview") {
                if let Some(g) = args.get(2) { app.set(Slot::Game, g.clone()); }
                if let Some(d) = args.get(3) { app.set(Slot::Dlc, d.clone()); }
                match args.get(4).map(String::as_str) {
                    Some("work") => {
                        let p = Progress { fraction: 0.42, step: "Compilando los shaders para tu tarjeta gráfica (game)".into(), log: vec!["Comprobando el juego".into(), "Empaquetando el código del juego (eboot)".into(), "Traduciendo los shaders del juego".into(), "  game: 4376 traducidos".into()], ..Default::default() };
                        app.progress = Some(Arc::new(Mutex::new(p)));
                        app.page = Page::Work;
                    }
                    Some("done") => app.page = Page::Done,
                    _ => {}
                }
            }
            app
        }

        fn set(&mut self, slot: Slot, path: String) {
            let p = Path::new(&path);
            match slot {
                Slot::Game => self.game_check = Some(check::check_game(p)),
                Slot::Patch => {
                    let eb = p.join("eboot.bin");
                    self.patch_check = Some(if eb.exists() { check::check_eboot(&eb) } else { Eboot::Unreadable("no hay eboot.bin en esa carpeta".into()) });
                }
                Slot::Dlc => self.dlc_found = Some(check::scan_dlc(p)),
            }
            match slot {
                Slot::Game => self.game = path,
                Slot::Patch => self.patch = path,
                Slot::Dlc => self.dlc = path,
            }
            self.notice = None;
        }

        fn game_is_109(&self) -> bool { self.game_check.as_ref().is_some_and(|g| g.ok() && g.eboot == Eboot::Ok109) }

        fn ready(&self) -> bool {
            let game = self.game_check.as_ref().is_some_and(|g| g.ok() && matches!(g.eboot, Eboot::Ok109 | Eboot::OtherVersion(_)));
            game && (self.game_is_109() || self.patch_check == Some(Eboot::Ok109)) && !self.target.trim().is_empty()
        }

        fn plan(&self) -> Plan {
            Plan {
                game: PathBuf::from(&self.game),
                patch: (!self.game_is_109() && !self.patch.is_empty()).then(|| PathBuf::from(&self.patch)),
                dlc: self.dlc_found.as_ref().filter(|d| !d.0.is_empty()).map(|_| PathBuf::from(&self.dlc)),
                target: PathBuf::from(&self.target),
                desktop: self.desktop,
                start_menu: self.start_menu,
            }
        }

        fn start(&mut self) {
            self.target = own_folder(&self.target);
            let shared: Shared = Arc::new(Mutex::new(Progress::default()));
            self.progress = Some(shared.clone());
            let plan = self.plan();
            std::thread::spawn(move || {
                let steps: [(&str, f32, &dyn Fn(&Plan, &Shared) -> Result<(), String>); 4] = [
                    ("Copiando el programa", 1.0, &copy_program),
                    ("Preparando los shaders para tu tarjeta gráfica", 20.0, &crate::shaders_step),
                    ("Creando los accesos directos", 0.5, &shortcuts),
                    ("Registrando la desinstalación", 0.5, &register),
                ];
                let r = install::run(&plan, &shared, &steps);
                let mut g = shared.lock().unwrap();
                g.done = true;
                if let Err(e) = r {
                    g.log.push(format!("Error: {e}"));
                    g.error = Some(e);
                }
            });
            self.page = Page::Work;
        }

        /// Las dos partes de actualizar. Todo queda en out\update.log, por si algo va mal en el PC de otro.
        fn start_update(&mut self, job: Job, ctx: &egui::Context) {
            let shared: Shared = Arc::new(Mutex::new(Progress { step: "Preparando".into(), ..Default::default() }));
            self.progress = Some(shared.clone());
            self.job = job.clone();
            self.page = Page::Work;
            self.details = false;
            let ctx = ctx.clone();
            std::thread::spawn(move || {
                let r = match &job {
                    Job::Fetch(dir) => fetch(dir, &shared),
                    Job::Apply { dir, reopen } => apply(dir, &shared).and_then(|_| if *reopen { play(dir).map(|_| true) } else { Ok(false) }),
                    Job::Install => return,
                };
                let mut g = shared.lock().unwrap();
                if let Err(e) = &r {
                    g.log.push(format!("Error: {e}"));
                }
                if let Some(dir) = job.updating() {
                    use std::io::Write;
                    let _ = std::fs::create_dir_all(dir.join("out"));
                    if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(dir.join("out").join("update.log")) {
                        let _ = writeln!(f, "== Setup.exe {VERSION}\n{}", g.log.join("\n"));
                    }
                }
                let close = matches!(r, Ok(true));
                g.error = r.err();
                g.done = !close;
                drop(g);
                if close {
                    ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                }
                ctx.request_repaint();
            });
        }

        fn installed_page(&mut self, ui: &mut egui::Ui) {
            let Some((dir, version)) = &self.installed else { return };
            ui.label(strong(format!("Ya tienes {APP}"), 24.0));
            ui.add(egui::Label::new(RichText::new(dir.display().to_string()).size(14.0).color(DIM)).truncate());
            ui.add_space(26.0);
            let (what, why) = if update::newer(VERSION, version) {
                (format!("Versión {version} → {VERSION}"), "Solo cambia el programa. Tus partidas y tus ajustes no se tocan.")
            } else if update::newer(version, VERSION) {
                (format!("Tienes la {version}, más nueva que esta ({VERSION})"), "Puedes volver a esta versión. Tus partidas y tus ajustes no se tocan.")
            } else {
                (format!("Versión {version}"), "Si el juego no se abre o falta algún archivo, «Reparar» lo repone. Tus partidas y tus ajustes no se tocan.")
            };
            ui.label(strong(what, 17.0));
            ui.add(egui::Label::new(RichText::new(why).size(14.0).color(DIM)).wrap());
            if !update::shaders_current(dir) {
                ui.add_space(8.0);
                ui.add(egui::Label::new(RichText::new("Esta vez también hay que compilar los shaders para tu tarjeta gráfica: unos 15 minutos.").size(14.0).color(WARN)).wrap());
            }
        }

        fn installed_footer(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
            let Some((dir, version)) = self.installed.clone() else { return };
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let label = if update::newer(VERSION, &version) { "Actualizar" } else if update::newer(&version, VERSION) { "Volver a esta" } else { "Reparar" };
                if primary(ui, true, label, 140.0) {
                    self.start_update(Job::Apply { dir: dir.clone(), reopen: false }, ctx);
                }
                if secondary(ui, "Instalar de cero…", 140.0) {
                    self.page = Page::Setup;
                }
                ui.with_layout(egui::Layout::left_to_right(egui::Align::Center), |ui| {
                    if secondary(ui, "Desinstalar…", 120.0) {
                        self.uninstall = Some(Uninstall::new(dir));
                    }
                });
            });
        }

        fn offer_page(&mut self, ui: &mut egui::Ui) {
            ui.label(strong("Hay una versión nueva", 24.0));
            ui.label(RichText::new(APP).size(14.0).color(DIM));
            ui.add_space(26.0);
            ui.label(strong(format!("Versión {VERSION} → {}", self.offer), 17.0));
            ui.add(egui::Label::new(RichText::new("Se descarga, se pone y el juego se abre solo al terminar. Tus partidas y tus ajustes no se tocan.").size(14.0).color(DIM)).wrap());
        }

        fn offer_footer(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let enter = ctx.memory(|m| m.focused().is_none()) && ctx.input(|i| i.key_pressed(egui::Key::Enter));
                if primary(ui, true, "Actualizar y jugar", 160.0) || enter {
                    self.start_update(Job::Fetch(own_dir()), ctx);
                }
                if secondary(ui, "Jugar sin actualizar", 160.0) && play(&own_dir()).is_ok() {
                    ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                }
            });
        }

        fn game_status(&self) -> Option<Status> {
            let g = self.game_check.as_ref()?;
            Some(if !g.ok() {
                Status { text: format!("No es la carpeta del juego: falta {}", g.missing.join(", ")), color: BAD }
            } else {
                match &g.eboot {
                    Eboot::Ok109 => Status { text: "Bloodborne 1.09".into(), color: OK },
                    Eboot::OtherVersion(_) => Status { text: "Bloodborne, versión anterior: añade la actualización 1.09".into(), color: WARN },
                    e => Status { text: e.explain(), color: BAD },
                }
            })
        }

        fn patch_status(&self) -> Option<Status> {
            if self.game_is_109() {
                return Some(Status { text: "No hace falta: tu juego ya es la 1.09".into(), color: DIM });
            }
            let e = self.patch_check.as_ref()?;
            Some(match e {
                Eboot::Ok109 => Status { text: "Actualización 1.09".into(), color: OK },
                e => Status { text: e.explain(), color: BAD },
            })
        }

        fn dlc_status(&self) -> Option<Status> {
            let (ok, other) = self.dlc_found.as_ref()?;
            Some(if ok.is_empty() {
                Status { text: if other.is_empty() { "No hay ningún .pkg en esa carpeta".into() } else { format!("Ninguno es de Bloodborne ({})", other.join(", ")) }, color: BAD }
            } else {
                let names: Vec<String> = ok.iter().map(|d| d.title.trim().trim_start_matches("Bloodborne").trim().to_string()).collect();
                Status { text: names.join(" · "), color: OK }
            })
        }

        /// Una fila: nombre, carpeta o pista, estado y «Buscar». Devuelve la carpeta elegida.
        fn source_row(ui: &mut egui::Ui, title: &str, hint: &str, path: &str, status: Option<Status>, enabled: bool) -> Option<String> {
            let mut picked = None;
            let filled = status.as_ref().is_some_and(|s| s.color == OK);
            let stroke = if filled { OK.linear_multiply(0.35) } else { LINE };
            egui::Frame::none().fill(SURFACE).stroke(egui::Stroke::new(1.0_f32, stroke)).rounding(egui::Rounding::same(8.0)).inner_margin(egui::Margin::symmetric(16.0, 12.0)).show(ui, |ui| {
                ui.set_width(ui.available_width());
                ui.horizontal(|ui| {
                    let mark = match &status { Some(s) if s.color == OK => ("✔", OK), Some(s) if s.color == BAD => ("✖", BAD), Some(s) if s.color == WARN => ("!", WARN), _ => ("○", DIM) };
                    ui.add_sized([18.0, 20.0], egui::Label::new(RichText::new(mark.0).size(15.0).color(mark.1)));
                    ui.vertical(|ui| {
                        ui.set_width(ui.available_width() - 100.0);
                        ui.label(strong(title, 15.0).color(if enabled { INK } else { DIM }));
                        if !path.is_empty() && enabled {
                            ui.add(egui::Label::new(RichText::new(path).size(12.5).color(DIM)).truncate());
                        }
                        match &status {
                            Some(s) => { ui.add(egui::Label::new(RichText::new(&s.text).size(13.0).color(s.color)).wrap()); }
                            None => { ui.add(egui::Label::new(RichText::new(hint).size(13.0).color(DIM)).wrap()); }
                        }
                    });
                    if enabled {
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            if secondary(ui, if path.is_empty() { "Buscar…" } else { "Cambiar…" }, 88.0) {
                                picked = pick_folder(path);
                            }
                        });
                    }
                });
            });
            picked
        }

        fn setup_page(&mut self, ui: &mut egui::Ui) {
            ui.label(strong(APP, 24.0));
            ui.label(RichText::new("Elige tus carpetas o arrástralas a esta ventana.").size(14.0).color(DIM));
            ui.add_space(14.0);

            let rows: [(Slot, &str, &str); 3] = [
                (Slot::Game, "Juego", "La carpeta CUSA00900 volcada de tu PS4"),
                (Slot::Patch, "Actualización 1.09", "Solo si tu juego no es ya la 1.09"),
                (Slot::Dlc, "DLC (opcional)", "La carpeta con los .pkg de The Old Hunters y los sombreros"),
            ];
            for (slot, title, hint) in rows {
                let (path, status, enabled) = match slot {
                    Slot::Game => (self.game.clone(), self.game_status(), true),
                    Slot::Patch => (self.patch.clone(), self.patch_status(), !self.game_is_109()),
                    Slot::Dlc => (self.dlc.clone(), self.dlc_status(), true),
                };
                if let Some(p) = Self::source_row(ui, title, hint, &path, status, enabled) {
                    self.set(slot, p);
                }
                ui.add_space(4.0);
            }
            if let Some(n) = &self.notice {
                ui.label(RichText::new(n).size(13.0).color(BAD));
            }

            ui.add_space(14.0);
            ui.label(strong("Instalar en", 14.0));
            ui.allocate_ui_with_layout(egui::vec2(ui.available_width(), 34.0), egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if secondary(ui, "Cambiar…", 88.0) {
                    if let Some(p) = pick_folder(&self.target) {
                        self.target = own_folder(&p);
                    }
                }
                ui.add(egui::TextEdit::singleline(&mut self.target).desired_width(ui.available_width()).margin(egui::vec2(8.0, 6.0)));
            });
            ui.label(RichText::new("Se crea la carpeta The Hunter's Dream. Unos 2 GB: el juego no se copia, se lee de su carpeta.").size(12.5).color(DIM));
            ui.add_space(6.0);
            ui.horizontal(|ui| {
                ui.checkbox(&mut self.desktop, "Acceso directo en el escritorio");
                ui.add_space(12.0);
                ui.checkbox(&mut self.start_menu, "En el menú Inicio");
            });
        }

        fn setup_footer(&mut self, ui: &mut egui::Ui) {
            ui.horizontal(|ui| {
                let game_usable = self.game_check.as_ref().is_some_and(|g| g.ok() && matches!(g.eboot, Eboot::Ok109 | Eboot::OtherVersion(_)));
                let hint = if self.game.is_empty() {
                    "Falta la carpeta del juego"
                } else if !game_usable {
                    "Esa carpeta no sirve: mira el aviso en rojo"
                } else if !self.game_is_109() && self.patch_check != Some(Eboot::Ok109) {
                    "Falta la actualización 1.09"
                } else if self.target.trim().is_empty() {
                    "Falta la carpeta donde instalar"
                } else {
                    "La primera vez tarda unos 15 minutos"
                };
                ui.label(RichText::new(hint).size(13.0).color(DIM));
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if primary(ui, self.ready(), "Instalar", 140.0) {
                        self.start();
                    }
                });
            });
        }

        fn work_page(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
            let p = self.progress.as_ref().unwrap().lock().unwrap().clone();
            if p.done && p.error.is_none() {
                self.page = Page::Done;
            }
            let failed = p.done && p.error.is_some();
            let (title, text) = match (self.job.updating().is_some(), failed) {
                (false, false) => ("Instalando", "Prepara el código del juego y compila sus shaders para tu tarjeta gráfica."),
                (false, true) => ("No se pudo instalar", "Nada de tu juego se ha tocado. Puedes volver y probar otra vez."),
                (true, false) => ("Actualizando", "Tus partidas y tus ajustes no se tocan."),
                (true, true) => ("No se pudo actualizar", "Tus partidas y tus ajustes están como estaban."),
            };
            ui.label(strong(title, 24.0));
            ui.label(RichText::new(text).size(14.0).color(DIM));
            ui.add_space(26.0);
            ui.horizontal(|ui| {
                ui.label(strong(&p.step, 14.0));
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    ui.label(RichText::new(format!("{:.0} %", p.fraction * 100.0)).size(14.0).color(DIM));
                });
            });
            ui.add_space(4.0);
            let (rect, _) = ui.allocate_exact_size(egui::vec2(ui.available_width(), 8.0), egui::Sense::hover());
            ui.painter().rect_filled(rect, egui::Rounding::same(4.0), SURFACE_HI);
            let mut bar = rect;
            bar.set_width(rect.width() * p.fraction.clamp(0.0, 1.0));
            ui.painter().rect_filled(bar, egui::Rounding::same(4.0), if failed { BAD } else { ACCENT });
            if let Some(e) = &p.error {
                ui.add_space(14.0);
                egui::Frame::none().fill(BAD.linear_multiply(0.12)).rounding(egui::Rounding::same(8.0)).inner_margin(egui::Margin::same(12.0)).show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    ui.add(egui::Label::new(RichText::new(e).size(13.5).color(BAD)).wrap());
                });
            }
            ui.add_space(18.0);
            let open = failed || self.details;
            if ui.add(egui::Label::new(RichText::new(if open { "Ocultar detalles" } else { "Ver detalles" }).size(13.0).color(DIM)).sense(egui::Sense::click())).on_hover_cursor(egui::CursorIcon::PointingHand).clicked() {
                self.details = !self.details;
            }
            if open {
                egui::Frame::none().fill(SURFACE).rounding(egui::Rounding::same(8.0)).inner_margin(egui::Margin::same(12.0)).show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    egui::ScrollArea::vertical().max_height(170.0).stick_to_bottom(true).show(ui, |ui| {
                        for l in &p.log {
                            ui.label(RichText::new(l).size(12.5).color(DIM).monospace());
                        }
                    });
                });
            }
            if !p.done {
                ctx.request_repaint_after(std::time::Duration::from_millis(100));
            }
        }

        fn work_footer(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
            let failed = self.progress.as_ref().is_some_and(|p| { let g = p.lock().unwrap(); g.done && g.error.is_some() });
            ui.horizontal(|ui| {
                let hint = match &self.job { _ if failed => "", Job::Install | Job::Apply { reopen: false, .. } => "Puedes dejarlo en segundo plano.", _ => "El juego se abre solo al terminar." };
                ui.label(RichText::new(hint).size(13.0).color(DIM));
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if !failed {
                        return;
                    }
                    if let Some(dir) = self.job.updating().map(Path::to_path_buf) {
                        if primary(ui, true, "Reintentar", 140.0) {
                            self.start_update(self.job.clone(), ctx);
                        }
                        if dir.join("bbnative.exe").exists() && secondary(ui, "Jugar sin actualizar", 160.0) && play(&dir).is_ok() {
                            ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                        }
                    } else if secondary(ui, "Volver", 100.0) {
                        self.page = Page::Setup;
                    }
                });
            });
        }

        fn done_page(&mut self, ui: &mut egui::Ui) {
            ui.add_space(40.0);
            ui.vertical_centered(|ui| {
                ui.label(RichText::new("✔").size(40.0).color(OK));
                ui.add_space(8.0);
                ui.label(strong("Listo para jugar", 26.0));
                ui.add_space(6.0);
                ui.label(RichText::new("Con un mando de Xbox o compatible. Back + Start abre las opciones: pantalla, resolución y 30 o 60 fps.").size(14.0).color(DIM));
                ui.add_space(4.0);
                ui.add(egui::Label::new(RichText::new(&self.target).size(12.5).color(DIM)).truncate());
            });
        }

        fn done_footer(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if primary(ui, true, "Jugar", 140.0) {
                    let _ = play(Path::new(&self.target));
                    ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                }
                if secondary(ui, "Cerrar", 100.0) {
                    ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                }
            });
        }

        fn uninstall_page(&mut self, ui: &mut egui::Ui) {
            let u = self.uninstall.as_mut().unwrap();
            let line = |ui: &mut egui::Ui, text: String, color: Color32| { ui.add(egui::Label::new(RichText::new(text).size(14.0).color(color)).wrap()); };
            match &u.result {
                None => {
                    ui.label(strong(format!("Desinstalar {APP}"), 24.0));
                    line(ui, format!("Se quita de {}. Tu copia del juego y tus DLC no se tocan.", u.dir.display()), DIM);
                    ui.add_space(16.0);
                    ui.checkbox(&mut u.keep, "Conservar mis partidas y mis ajustes");
                    if !u.keep {
                        line(ui, "Tus partidas se borrarán para siempre.".into(), WARN);
                    }
                }
                Some(Ok(r)) => {
                    ui.label(strong("Desinstalado", 24.0));
                    if u.keep {
                        line(ui, format!("Tus partidas y tus ajustes siguen en {}. Si vuelves a instalar en esa carpeta, los tendrás otra vez.", u.dir.display()), DIM);
                    }
                    let other: Vec<&str> = r.left.iter().map(String::as_str).filter(|n| !(u.keep && ["user", "settings.ini"].contains(n))).collect();
                    if !other.is_empty() {
                        ui.add_space(12.0);
                        line(ui, format!("En la carpeta queda lo que no puso el instalador: {}", other.join(", ")), DIM);
                    }
                }
                Some(Err(failed)) => {
                    ui.label(strong("No se pudo desinstalar", 24.0));
                    ui.add_space(12.0);
                    for f in failed {
                        line(ui, format!("✖  {f}"), BAD);
                    }
                }
            }
        }

        fn uninstall_footer(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
            let u = self.uninstall.as_mut().unwrap();
            let mut back = false;
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if matches!(u.result, Some(Ok(_))) {
                    if primary(ui, true, "Cerrar", 140.0) {
                        ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                    }
                    return;
                }
                if primary(ui, true, if u.result.is_some() { "Reintentar" } else { "Desinstalar" }, 140.0) {
                    u.run();
                }
                back = secondary(ui, "Cancelar", 100.0);
            });
            if back {
                self.uninstall = None;
                if self.installed.is_none() {  // abierto desde Windows, con --uninstall: no hay otra página a la que volver
                    ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                }
            }
        }

        /// Carpetas o archivos soltados en la ventana: cada uno va a su sitio.
        fn dropped(&mut self, ctx: &egui::Context) {
            let files: Vec<PathBuf> = ctx.input(|i| i.raw.dropped_files.iter().filter_map(|f| f.path.clone()).collect());
            if self.page != Page::Setup || self.uninstall.is_some() {
                return;
            }
            for f in files {
                match classify(&f, !self.game.is_empty()) {
                    Some((slot, dir)) => self.set(slot, dir.display().to_string()),
                    None => self.notice = Some(format!("{}: no es el juego, la actualización ni una carpeta de DLC", f.display())),
                }
            }
        }
    }

    impl eframe::App for App {
        fn update(&mut self, ctx: &egui::Context, _: &mut eframe::Frame) {
            self.dropped(ctx);
            let footer = egui::Frame::none().fill(SURFACE).inner_margin(egui::Margin::symmetric(28.0, 14.0)).stroke(egui::Stroke::new(1.0_f32, LINE));
            egui::TopBottomPanel::bottom("footer").frame(footer).show(ctx, |ui| {
                if self.uninstall.is_some() {
                    return self.uninstall_footer(ui, ctx);
                }
                match self.page {
                    Page::Setup => self.setup_footer(ui),
                    Page::Installed => self.installed_footer(ui, ctx),
                    Page::Offer => self.offer_footer(ui, ctx),
                    Page::Work => self.work_footer(ui, ctx),
                    Page::Done => self.done_footer(ui, ctx),
                }
            });
            let body = egui::Frame::none().fill(BG).inner_margin(egui::Margin { left: 28.0, right: 28.0, top: 24.0, bottom: 16.0 });
            egui::CentralPanel::default().frame(body).show(ctx, |ui| {
                if self.uninstall.is_some() {
                    return self.uninstall_page(ui);
                }
                match self.page {
                    Page::Setup => self.setup_page(ui),
                    Page::Installed => self.installed_page(ui),
                    Page::Offer => self.offer_page(ui),
                    Page::Work => self.work_page(ui, ctx),
                    Page::Done => self.done_page(ui),
                }
            });
            // Al arrastrar algo encima: un velo con lo que va a pasar
            if self.page == Page::Setup && self.uninstall.is_none() && ctx.input(|i| !i.raw.hovered_files.is_empty()) {
                let screen = ctx.screen_rect();
                let painter = ctx.layer_painter(egui::LayerId::new(egui::Order::Foreground, egui::Id::new("drop")));
                painter.rect_filled(screen, egui::Rounding::same(0.0), Color32::from_black_alpha(200));
                painter.rect_stroke(screen.shrink(12.0), egui::Rounding::same(10.0), egui::Stroke::new(2.0_f32, ACCENT));
                painter.text(screen.center(), egui::Align2::CENTER_CENTER, "Suelta la carpeta del juego, updates o DLC's", egui::FontId::new(17.0, semi()), INK);
            }
        }
    }

    /// El icono de la ventana: una luna creciente dorada, dibujada aquí (no hay arte del juego en el programa).
    fn window_icon() -> egui::IconData {
        let n = 64usize;
        let mut rgba = vec![0u8; n * n * 4];
        for y in 0..n {
            for x in 0..n {
                let (fx, fy) = (x as f32 + 0.5, y as f32 + 0.5);
                let d1 = ((fx - 32.0).powi(2) + (fy - 32.0).powi(2)).sqrt();
                let d2 = ((fx - 42.0).powi(2) + (fy - 25.0).powi(2)).sqrt();
                let a = ((27.0 - d1).clamp(0.0, 1.0) * (d2 - 22.0).clamp(0.0, 1.0) * 255.0) as u8;
                let i = (y * n + x) * 4;
                rgba[i..i + 4].copy_from_slice(&[204, 168, 98, a]);
            }
        }
        egui::IconData { rgba, width: n as u32, height: n as u32 }
    }

    fn copy_program(plan: &Plan, _: &Shared) -> Result<(), String> {
        let w = |name: &str, data: &[u8]| std::fs::write(plan.target.join(name), data).map_err(|e| format!("{name}: {e}"));
        w("bbnative.exe", BBNATIVE)?;
        w("bbfxc.exe", BBFXC)?;
        let me = std::env::current_exe().map_err(|e| e.to_string())?;
        let dest = plan.target.join("Setup.exe");
        if me != dest {
            std::fs::copy(&me, &dest).map_err(|e| format!("Setup.exe: {e}"))?;
        }
        icon(plan);
        uninstall_link(plan)
    }

    /// Lo instalado según «Agregar o quitar programas», si sigue ahí: carpeta y versión.
    fn installed() -> Option<(PathBuf, String)> {
        let k = winreg::RegKey::predef(winreg::enums::HKEY_CURRENT_USER).open_subkey(REG_KEY).ok()?;
        let dir = PathBuf::from(k.get_value::<String, _>("InstallLocation").ok()?);
        let version = k.get_value::<String, _>("DisplayVersion").ok()?;
        dir.join("thd.ini").exists().then_some((dir, version))
    }

    /// La carpeta de este programa: en el instalado, la del juego.
    fn own_dir() -> PathBuf {
        std::env::current_exe().ok().and_then(|e| e.parent().map(Path::to_path_buf)).unwrap_or_default()
    }

    /// Abre el juego. THD_NO_OFFER: desde aquí ya se ha decidido si actualizar, que no lo vuelva a preguntar (#124). Puede ser una
    /// versión anterior, si la actualización ha fallado: por eso no es una opción, que no conocería y no se abriría.
    fn play(dir: &Path) -> Result<(), String> {
        std::process::Command::new(dir.join("bbnative.exe")).env("THD_NO_OFFER", "1").current_dir(dir).spawn().map(|_| ()).map_err(|e| format!("no se puede abrir el juego: {e}"))
    }

    /// Primera parte, en el Setup.exe instalado: baja el de la última versión, lo comprueba y lo abre. Ok(true): cerrar esta ventana.
    fn fetch(dir: &Path, p: &Shared) -> Result<bool, String> {
        let say = |step: String, x: f32| { let mut g = p.lock().unwrap(); g.fraction = x; g.log.push(step.clone()); g.step = step; };
        if !dir.join("thd.ini").exists() {
            return Err(format!("en {} no hay nada instalado", dir.display()));
        }
        let data = if let Ok(local) = std::env::var("THD_UPDATE_FROM") {  // pruebas: un Setup.exe del disco en vez del publicado
            say(format!("Copiando {local}"), 0.5);
            std::fs::read(&local).map_err(|e| format!("{local}: {e}"))?
        } else {
            say("Buscando la última versión".into(), 0.0);
            let r = update::latest()?;
            if !update::newer(&r.version, VERSION) {
                say(format!("Ya tienes la última versión ({VERSION})"), 1.0);
                update::wait_free(&[dir.join("bbnative.exe")], std::time::Duration::from_secs(60))?;
                return play(dir).map(|_| true);
            }
            say(format!("Descargando la versión {}", r.version), 0.05);
            let data = update::get(&r.url, r.size, &mut |n| p.lock().unwrap().fraction = 0.05 + 0.9 * n as f32 / r.size.max(1) as f32)?;
            update::verify(&data, &r)?;
            data
        };
        let new = dir.join("update");
        let _ = std::fs::remove_dir_all(&new);
        std::fs::create_dir_all(&new).map_err(|e| e.to_string())?;
        std::fs::write(new.join("Setup.exe"), &data).map_err(|e| format!("Setup.exe: {e}"))?;
        say("Abriendo el instalador nuevo".into(), 1.0);
        std::process::Command::new(new.join("Setup.exe")).arg("--apply").arg(dir).spawn().map_err(|e| format!("Windows no deja abrir el instalador nuevo: {e}"))?;
        Ok(true)
    }

    /// Segunda parte, en el Setup.exe nuevo: la misma instalación, con lo que ya eligió el jugador (thd.ini), sin partidas ni ajustes.
    fn apply(dir: &Path, p: &Shared) -> Result<(), String> {
        p.lock().unwrap().step = "Esperando a que se cierre el juego".into();
        update::wait_free(&[dir.join("bbnative.exe"), dir.join("Setup.exe")], std::time::Duration::from_secs(60))?;
        let plan = update::plan_of(dir)?;
        let shaders = if update::shaders_current(dir) { 0.1 } else { 50.0 };
        install::run(&plan, p, &[
            ("Revisando los shaders", shaders, &update_shaders),
            ("Cambiando el programa", 1.0, &swap_program),
            ("Revisando los accesos directos", 0.1, &repair),
        ])
    }

    /// Solo si cambiaron: se compilan aparte (update\) y se ponen al final, para que la versión anterior siga sirviendo si se corta.
    fn update_shaders(plan: &Plan, p: &Shared) -> Result<(), String> {
        if update::shaders_current(&plan.target) {
            p.lock().unwrap().log.push("  no cambian: no hay que compilar nada".into());
            return update::mark_shaders(&plan.target);
        }
        let apart = Plan { target: plan.target.join("update"), ..plan.clone() };
        let from = apart.target.join("modules");
        std::fs::create_dir_all(&from).map_err(|e| e.to_string())?;
        std::fs::write(apart.target.join("bbfxc.exe"), BBFXC).map_err(|e| format!("bbfxc.exe: {e}"))?;
        crate::shaders_step(&apart, p)?;
        for pak in ["shaders.pak", "eboot.pak", "yebis-only.pak"] {
            std::fs::rename(from.join(pak), plan.target.join("modules").join(pak)).map_err(|e| format!("{pak}: {e}"))?;
        }
        update::mark_shaders(&plan.target)
    }

    fn swap_program(plan: &Plan, _: &Shared) -> Result<(), String> {
        let at = |n: &str| plan.target.join(n);
        update::swap(&at("bbnative.exe"), &at("bbnative.prev.exe"), BBNATIVE, std::time::Duration::from_secs(2))?;
        std::fs::write(at("bbfxc.exe"), BBFXC).map_err(|e| format!("bbfxc.exe: {e}"))?;
        let me = std::env::current_exe().map_err(|e| e.to_string())?;
        if me != at("Setup.exe") {
            std::fs::copy(&me, at("Setup.exe")).map_err(|e| format!("Setup.exe: {e}"))?;
        }
        Ok(())
    }

    /// Repone los accesos directos que falten de los que se crearon y pone la versión nueva en «Agregar o quitar programas»,
    /// si lo registrado es esta carpeta y no otra.
    fn repair(plan: &Plan, p: &Shared) -> Result<(), String> {
        if let Err(e) = uninstall_link(plan) { p.lock().unwrap().log.push(format!("  {e}")); }
        for l in std::fs::read_to_string(plan.target.join("shortcuts.txt")).unwrap_or_default().lines().map(Path::new).filter(|l| !l.as_os_str().is_empty()) {
            if l.exists() {
                continue;
            }
            match shortcut(plan, l) {
                Ok(()) => p.lock().unwrap().log.push(format!("  repuesto: {}", l.display())),
                Err(e) => p.lock().unwrap().log.push(format!("  {e}")),
            }
        }
        let hkcu = winreg::RegKey::predef(winreg::enums::HKEY_CURRENT_USER);
        if installed().is_some_and(|(dir, _)| dir.to_string_lossy().eq_ignore_ascii_case(&plan.target.to_string_lossy())) {
            let k = hkcu.open_subkey_with_flags(REG_KEY, winreg::enums::KEY_SET_VALUE).map_err(|e| e.to_string())?;
            k.set_value("DisplayVersion", &VERSION.to_string()).map_err(|e| e.to_string())?;
        }
        Ok(())
    }

    /// El icono de los accesos directos: el del juego del jugador (sce_sys/icon0.png), metido tal cual en un .ico.
    fn icon(plan: &Plan) {
        let Ok(png) = std::fs::read(install::game_file(plan, "sce_sys/icon0.png")) else { return };
        let mut ico = vec![0u8, 0, 1, 0, 1, 0];
        ico.extend([0u8, 0, 0, 0, 1, 0, 32, 0]); // 256×256 (0 = 256), sin paleta, 1 plano, 32 bits
        ico.extend((png.len() as u32).to_le_bytes());
        ico.extend(22u32.to_le_bytes());
        ico.extend(png);
        let _ = std::fs::write(plan.target.join("thd.ico"), ico);
    }

    fn known_folder(var: &str, tail: &str) -> Option<PathBuf> {
        std::env::var(var).ok().map(|b| PathBuf::from(b).join(tail))
    }

    fn shortcut_dirs(plan: &Plan) -> Vec<PathBuf> {
        let mut v = Vec::new();
        if plan.desktop {
            v.push(shell_folder("Desktop", "Desktop"));
        }
        if plan.start_menu {
            v.extend(known_folder("APPDATA", r"Microsoft\Windows\Start Menu\Programs"));
        }
        v
    }

    fn shortcut(plan: &Plan, at: &Path) -> Result<(), String> {
        let mut l = mslnk::ShellLink::new(plan.target.join("bbnative.exe")).map_err(|e| e.to_string())?;
        l.set_working_dir(Some(plan.target.display().to_string()));
        l.set_name(Some(APP.to_string()));
        if plan.target.join("thd.ico").exists() {
            l.set_icon_location(Some(plan.target.join("thd.ico").display().to_string()));
        }
        l.create_lnk(at).map_err(|e| format!("{}: {e}", at.display()))
    }

    /// «Uninstall» en la carpeta del juego: nadie adivina que se desinstala con Setup.exe (#126).
    fn uninstall_link(plan: &Plan) -> Result<(), String> {
        let at = plan.target.join(uninstall::LINK);
        let mut l = mslnk::ShellLink::new(plan.target.join("Setup.exe")).map_err(|e| e.to_string())?;
        l.set_arguments(Some("--uninstall".into()));
        l.set_name(Some(format!("Desinstalar {APP}")));
        l.create_lnk(&at).map_err(|e| format!("{}: {e}", at.display()))
    }

    fn shortcuts(plan: &Plan, p: &Shared) -> Result<(), String> {
        for dir in shortcut_dirs(plan) {
            let at = dir.join(format!("{APP}.lnk"));
            shortcut(plan, &at)?;
            p.lock().unwrap().log.push(format!("Acceso directo: {}", at.display()));
        }
        // la lista, para borrarlos al desinstalar
        let list: Vec<String> = shortcut_dirs(plan).iter().map(|d| d.join(format!("{APP}.lnk")).display().to_string()).collect();
        std::fs::write(plan.target.join("shortcuts.txt"), list.join("\n")).map_err(|e| e.to_string())
    }

    fn register(plan: &Plan, _: &Shared) -> Result<(), String> {
        let hkcu = winreg::RegKey::predef(winreg::enums::HKEY_CURRENT_USER);
        let (k, _) = hkcu.create_subkey(REG_KEY).map_err(|e| e.to_string())?;
        let dir = plan.target.display().to_string();
        let set = |n: &str, v: &str| k.set_value(n, &v.to_string()).map_err(|e| e.to_string());
        set("DisplayName", APP)?;
        set("DisplayVersion", VERSION)?;
        set("Publisher", "The Hunter's Dream")?;
        set("InstallLocation", &dir)?;
        set("DisplayIcon", &format!("{dir}\\thd.ico"))?;
        set("UninstallString", &format!("\"{dir}\\Setup.exe\" --uninstall"))?;
        k.set_value("NoModify", &1u32).map_err(|e| e.to_string())?;
        k.set_value("NoRepair", &1u32).map_err(|e| e.to_string())
    }

    /// Setup.exe --auto JUEGO DESTINO [--patch CARPETA] [--dlc CARPETA] [--shaders-from CARPETA]: sin ventanas, para las
    /// pruebas. Sin accesos directos ni registro; escribe el avance en DESTINO\\install.log y sale con 0 si todo fue bien.
    fn auto(args: &[String]) -> ! {
        let mut plan = Plan { game: args[0].clone().into(), target: args[1].clone().into(), ..Default::default() };
        let mut it = args[2..].iter();
        while let Some(a) = it.next() {
            let v = it.next().map(PathBuf::from);
            match a.as_str() {
                "--patch" => plan.patch = v,
                "--dlc" => plan.dlc = v,
                "--shaders-from" => *SHADERS_FROM.lock().unwrap() = v,
                _ => {}
            }
        }
        let shared: Shared = Arc::new(Mutex::new(Progress::default()));
        let steps: [(&str, f32, &dyn Fn(&Plan, &Shared) -> Result<(), String>); 2] =
            [("Copiando el programa", 1.0, &copy_program), ("Preparando los shaders para tu tarjeta gráfica", 20.0, &crate::shaders_step)];
        let r = install::run(&plan, &shared, &steps);
        let mut log = shared.lock().unwrap().log.join("\n");
        if let Err(e) = &r {
            log += &format!("\nError: {e}");
        }
        let _ = std::fs::create_dir_all(&plan.target);
        let _ = std::fs::write(plan.target.join("install.log"), log + "\n");
        std::process::exit(r.is_err() as i32)
    }

    pub static SHADERS_FROM: Mutex<Option<PathBuf>> = Mutex::new(None);

    pub fn main() -> eframe::Result<()> {
        let args: Vec<String> = std::env::args().skip(1).collect();
        if args.first().map(String::as_str) == Some("--auto") && args.len() >= 3 {
            auto(&args[1..]);
        }
        if args == ["--uninstall", "--quiet"] {  // sin ventana y conservando las partidas, para las pruebas
            let mut u = Uninstall::new(own_dir());
            u.run();
            erase_me();
            std::process::exit(!matches!(u.result, Some(Ok(_))) as i32)
        }
        let options = eframe::NativeOptions {
            viewport: egui::ViewportBuilder::default()
                .with_title(format!("{APP} {VERSION}"))
                .with_inner_size([760.0, 600.0])
                .with_resizable(false)
                .with_maximize_button(false)
                .with_drag_and_drop(true)
                .with_icon(Arc::new(window_icon())),
            ..Default::default()
        };
        let r = eframe::run_native(APP, options, Box::new(|cc| Ok(Box::new(App::new(cc)))));
        erase_me();
        r
    }

    /// Desinstalado desde el propio Setup.exe de la carpeta: se borra al cerrarse.
    fn erase_me() {
        if let Some(me) = ERASE.lock().unwrap().take() { let _ = uninstall::erase_later(&me); }
    }
}

/// Los shaders del juego, traducidos y compilados en el PC del jugador.
#[cfg(windows)]
fn shaders_step(plan: &thd::install::Plan, p: &thd::install::Shared) -> Result<(), String> {
    if let Some(dir) = win::SHADERS_FROM.lock().unwrap().clone() {
        // pruebas: los .pak ya hechos en otra carpeta
        for pak in ["shaders.pak", "eboot.pak", "yebis-only.pak"] {
            if dir.join(pak).exists() {
                std::fs::copy(dir.join(pak), plan.target.join("modules").join(pak)).map_err(|e| format!("{pak}: {e}"))?;
            }
        }
        return thd::update::mark_shaders(&plan.target);
    }
    let bbfxc = plan.target.join("bbfxc.exe");
    thd::install::shaders(plan, p, &|dir, pak, progress| bbfxc_run(&bbfxc, dir, pak, progress))
}

/// bbfxc.exe CARPETA SALIDA.pak, sin ventana. Escribe «N de M, S s» cada 500 shaders y al final un resumen.
#[cfg(windows)]
fn bbfxc_run(exe: &std::path::Path, dir: &std::path::Path, pak: &std::path::Path, progress: &mut dyn FnMut(f32)) -> Result<String, String> {
    use std::io::BufRead;
    use std::os::windows::process::CommandExt;
    let total = std::fs::read_to_string(dir.join("list.tsv")).map(|t| t.lines().count()).unwrap_or(1).max(1);
    let mut child = std::process::Command::new(exe)
        .arg(dir).arg(pak)
        .stdout(std::process::Stdio::piped())
        .creation_flags(0x0800_0000)
        .spawn().map_err(|e| format!("bbfxc.exe: {e}"))?;
    let (mut last, mut summary) = (String::new(), String::new());
    for line in std::io::BufReader::new(child.stdout.take().unwrap()).lines().map_while(Result::ok) {
        if line.contains("compilados") {
            summary = line.clone();
        } else if let Some(n) = line.split(" de ").next().and_then(|n| n.trim().parse::<usize>().ok()) {
            progress(n as f32 / total as f32);
        }
        last = line;
    }
    if !summary.is_empty() {
        last = summary;
    }
    let status = child.wait().map_err(|e| e.to_string())?;
    if !status.success() || !pak.exists() {
        return Err(format!("no se pudieron compilar los shaders: {last}"));
    }
    progress(1.0);
    Ok(last)
}
