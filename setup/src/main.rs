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

    const BBNATIVE: &[u8] = include_bytes!("../payload/bbnative.exe");
    const BBFXC: &[u8] = include_bytes!("../payload/bbfxc.exe");
    const VERSION: &str = env!("CARGO_PKG_VERSION");
    const APP: &str = "The Hunter's Dream";
    const REG_KEY: &str = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\TheHuntersDream";

    const OK: Color32 = Color32::from_rgb(120, 190, 120);
    const BAD: Color32 = Color32::from_rgb(230, 110, 100);
    const DIM: Color32 = Color32::from_rgb(160, 160, 165);
    const ACCENT: Color32 = Color32::from_rgb(196, 164, 98);

    #[derive(PartialEq, Clone, Copy)]
    enum Page { Welcome, Game, Patch, Dlc, Target, Work, Done }

    #[derive(PartialEq, Clone, Copy)]
    enum PatchMode { AlreadyIn, Separate }

    struct App {
        page: Page,
        game: String,
        game_check: Option<check::Game>,
        patch_mode: PatchMode,
        patch: String,
        patch_check: Option<Eboot>,
        dlc: String,
        dlc_found: Option<(Vec<check::Dlc>, Vec<String>)>,
        target: String,
        desktop: bool,
        start_menu: bool,
        progress: Option<Shared>,
        uninstall: Option<Uninstall>,
    }

    struct Uninstall { dir: PathBuf, keep_saves: bool, result: Option<Vec<String>> }

    fn default_target() -> String {
        let base = std::env::var("LOCALAPPDATA").unwrap_or_else(|_| "C:\\".into());
        format!("{base}\\Programs\\The Hunter's Dream")
    }

    fn pick_folder(current: &str) -> Option<String> {
        let mut d = rfd::FileDialog::new();
        if !current.is_empty() && Path::new(current).exists() {
            d = d.set_directory(current);
        }
        d.pick_folder().map(|p| p.display().to_string())
    }

    fn line(ui: &mut egui::Ui, ok: bool, text: &str) {
        ui.horizontal_wrapped(|ui| {
            ui.label(RichText::new(if ok { "✔" } else { "✖" }).color(if ok { OK } else { BAD }).strong());
            ui.label(text);
        });
    }

    fn path_row(ui: &mut egui::Ui, value: &mut String) -> bool {
        let mut changed = false;
        ui.horizontal(|ui| {
            let w = ui.available_width() - 90.0;
            changed |= ui.add(egui::TextEdit::singleline(value).desired_width(w)).changed();
            if ui.button("Elegir…").clicked() {
                if let Some(p) = pick_folder(value) {
                    *value = p;
                    changed = true;
                }
            }
        });
        changed
    }

    impl App {
        fn new(cc: &eframe::CreationContext) -> Self {
            let mut style = (*cc.egui_ctx.style()).clone();
            style.visuals = egui::Visuals::dark();
            style.visuals.selection.bg_fill = ACCENT.linear_multiply(0.6);
            style.visuals.hyperlink_color = ACCENT;
            style.spacing.item_spacing = egui::vec2(8.0, 8.0);
            for (t, f) in style.text_styles.iter_mut() {
                f.size = match t {
                    egui::TextStyle::Heading => 24.0,
                    egui::TextStyle::Small => 12.0,
                    _ => 15.0,
                };
            }
            cc.egui_ctx.set_style(style);
            let args: Vec<String> = std::env::args().collect();
            let uninstall = (args.get(1).map(String::as_str) == Some("--uninstall")).then(|| Uninstall {
                dir: std::env::current_exe().ok().and_then(|e| e.parent().map(Path::to_path_buf)).unwrap_or_default(),
                keep_saves: true,
                result: None,
            });
            App {
                page: Page::Welcome,
                game: String::new(),
                game_check: None,
                patch_mode: PatchMode::AlreadyIn,
                patch: String::new(),
                patch_check: None,
                dlc: String::new(),
                dlc_found: None,
                target: default_target(),
                desktop: true,
                start_menu: true,
                progress: None,
                uninstall,
            }
        }

        fn game_ok(&self) -> bool { self.game_check.as_ref().is_some_and(|g| g.ok()) }

        /// La 1.09 está si el eboot que se usará (el de la actualización o el del juego) es el bueno.
        fn version_ok(&self) -> bool {
            match self.patch_mode {
                PatchMode::AlreadyIn => self.game_check.as_ref().is_some_and(|g| g.eboot == Eboot::Ok109),
                PatchMode::Separate => self.patch_check == Some(Eboot::Ok109),
            }
        }

        fn plan(&self) -> Plan {
            Plan {
                game: PathBuf::from(&self.game),
                patch: (self.patch_mode == PatchMode::Separate).then(|| PathBuf::from(&self.patch)),
                dlc: self.dlc_found.as_ref().filter(|d| !d.0.is_empty()).map(|_| PathBuf::from(&self.dlc)),
                target: PathBuf::from(&self.target),
                desktop: self.desktop,
                start_menu: self.start_menu,
            }
        }

        fn nav(&mut self, ui: &mut egui::Ui, back: Option<Page>, next: Option<(Page, bool, &str)>) {
            ui.with_layout(egui::Layout::bottom_up(egui::Align::RIGHT), |ui| {
                ui.add_space(4.0);
                ui.horizontal(|ui| {
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if let Some((page, enabled, label)) = next {
                            if ui.add_enabled(enabled, egui::Button::new(RichText::new(label).strong()).min_size(egui::vec2(110.0, 30.0))).clicked() {
                                if page == Page::Work {
                                    self.start();
                                }
                                self.page = page;
                            }
                        }
                        if let Some(page) = back {
                            if ui.add(egui::Button::new("Atrás").min_size(egui::vec2(90.0, 30.0))).clicked() {
                                self.page = page;
                            }
                        }
                    });
                });
                ui.separator();
            });
        }

        fn start(&mut self) {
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
        }

        fn welcome(&mut self, ui: &mut egui::Ui) {
            ui.heading(RichText::new(APP).color(ACCENT));
            ui.label(RichText::new(format!("Bloodborne en PC, con tu propia copia · versión {VERSION}")).color(DIM));
            ui.add_space(10.0);
            ui.label("Este instalador no trae nada del juego: lo prepara a partir de lo que tú le das. Necesita tres cosas:");
            ui.add_space(4.0);
            egui::Grid::new("need").num_columns(2).spacing([16.0, 10.0]).show(ui, |ui| {
                ui.label(RichText::new("1. El juego").strong());
                ui.label("La carpeta CUSA00900 volcada de tu PS4, con eboot.bin, sce_module, sce_sys y dvdroot_ps4.");
                ui.end_row();
                ui.label(RichText::new("2. La actualización 1.09").strong());
                ui.label("Su carpeta volcada. Si tu juego ya es la 1.09, no hace falta: el port solo funciona con esa versión.");
                ui.end_row();
                ui.label(RichText::new("3. Los DLC (opcional)").strong());
                ui.label("Los .pkg de The Old Hunters y de los sombreros. Son licencias: el contenido viene con la 1.09.");
                ui.end_row();
            });
            ui.add_space(8.0);
            ui.label(RichText::new("No valen los .pkg del juego o de la actualización tal como se descargan de la tienda: están cifrados para tu consola.").color(DIM));
            self.nav(ui, None, Some((Page::Game, true, "Empezar")));
        }

        fn game_page(&mut self, ui: &mut egui::Ui) {
            ui.heading("1. El juego");
            ui.label("Elige la carpeta del juego volcada de tu PS4 (la que se llama CUSA00900).");
            if path_row(ui, &mut self.game) || (self.game_check.is_none() && !self.game.is_empty()) {
                self.game_check = Some(check::check_game(Path::new(&self.game)));
            }
            if let Some(g) = &self.game_check {
                ui.add_space(6.0);
                for need in ["eboot.bin", "sce_module/libc.prx", "sce_module/libSceFios2.prx", "sce_sys/param.sfo", "dvdroot_ps4"] {
                    let here = !g.missing.iter().any(|m| m == need);
                    line(ui, here, &if here { format!("{need}: está") } else { format!("{need}: no está") });
                }
                if g.ok() {
                    let ok = g.eboot == Eboot::Ok109;
                    let text = match &g.eboot {
                        Eboot::OtherVersion(_) => "eboot.bin de otra versión: en el paso siguiente, la carpeta de la actualización 1.09".to_string(),
                        e => e.explain(),
                    };
                    line(ui, ok || matches!(g.eboot, Eboot::OtherVersion(_)), &text);
                }
            }
            let ok = self.game_ok() && !matches!(self.game_check.as_ref().map(|g| &g.eboot), Some(Eboot::Encrypted | Eboot::Unreadable(_)));
            self.nav(ui, Some(Page::Welcome), Some((Page::Patch, ok, "Siguiente")));
        }

        fn patch_page(&mut self, ui: &mut egui::Ui) {
            ui.heading("2. La actualización 1.09");
            ui.label("El port está hecho para la 1.09 exacta: sus arreglos van a direcciones concretas de ese eboot.bin.");
            ui.add_space(4.0);
            let game_is_109 = self.game_check.as_ref().is_some_and(|g| g.eboot == Eboot::Ok109);
            ui.radio_value(&mut self.patch_mode, PatchMode::AlreadyIn, "Mi juego ya es la 1.09 (la actualización está dentro de su carpeta)");
            ui.radio_value(&mut self.patch_mode, PatchMode::Separate, "Tengo la actualización en otra carpeta (CUSA00900-patch o similar)");
            if self.patch_mode == PatchMode::Separate {
                if path_row(ui, &mut self.patch) || (self.patch_check.is_none() && !self.patch.is_empty()) {
                    let eb = Path::new(&self.patch).join("eboot.bin");
                    self.patch_check = Some(if eb.exists() { check::check_eboot(&eb) } else { Eboot::Unreadable("no hay eboot.bin en esa carpeta".into()) });
                }
                if let Some(e) = &self.patch_check {
                    line(ui, *e == Eboot::Ok109, &e.explain());
                }
            } else {
                line(ui, game_is_109, if game_is_109 { "El eboot.bin del juego es el de la 1.09" } else { "El eboot.bin del juego no es el de la 1.09: elige la carpeta de la actualización" });
            }
            let ok = self.version_ok();
            self.nav(ui, Some(Page::Game), Some((Page::Dlc, ok, "Siguiente")));
        }

        fn dlc_page(&mut self, ui: &mut egui::Ui) {
            ui.heading("3. Los DLC (opcional)");
            ui.label("Elige la carpeta donde tienes los .pkg de los DLC. Sin ellos, el juego funciona igual, sin The Old Hunters ni los sombreros.");
            if path_row(ui, &mut self.dlc) {
                self.dlc_found = Some(check::scan_dlc(Path::new(&self.dlc)));
            }
            match &self.dlc_found {
                Some((ok, other)) => {
                    if ok.is_empty() {
                        line(ui, false, "No hay DLC de Bloodborne en esa carpeta");
                    }
                    for d in ok {
                        line(ui, true, &format!("{} ({})", d.title.trim(), d.label));
                    }
                    for o in other {
                        line(ui, false, &format!("{o}: no es un DLC de Bloodborne; no se usa"));
                    }
                }
                None => {
                    ui.label(RichText::new("Sin carpeta: se instala sin DLC.").color(DIM));
                }
            }
            self.nav(ui, Some(Page::Patch), Some((Page::Target, true, "Siguiente")));
        }

        fn target_page(&mut self, ui: &mut egui::Ui) {
            ui.heading("Dónde instalar");
            ui.label("La carpeta del port: el programa, el código del juego preparado, los shaders y tus partidas. Unos 2 GB. El juego no se copia: se lee de donde está.");
            path_row(ui, &mut self.target);
            ui.add_space(6.0);
            ui.checkbox(&mut self.desktop, "Acceso directo en el escritorio");
            ui.checkbox(&mut self.start_menu, "Acceso directo en el menú Inicio");
            ui.add_space(6.0);
            ui.label(RichText::new("Las opciones (pantalla, resolución, 30 o 60 fps) están dentro del juego: Back + Start en el mando, o F1.").color(DIM));
            let ok = !self.target.trim().is_empty();
            self.nav(ui, Some(Page::Dlc), Some((Page::Work, ok, "Instalar")));
        }

        fn work_page(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
            let p = self.progress.as_ref().unwrap().lock().unwrap().clone();
            ui.heading(if !p.done { "Instalando" } else if p.error.is_some() { "No se pudo instalar" } else { "Instalado" });
            ui.add_space(6.0);
            ui.add(egui::ProgressBar::new(p.fraction).text(&p.step).animate(!p.done));
            ui.add_space(6.0);
            egui::ScrollArea::vertical().max_height(220.0).stick_to_bottom(true).show(ui, |ui| {
                for l in &p.log {
                    ui.label(RichText::new(l).color(DIM).small());
                }
            });
            if let Some(e) = &p.error {
                ui.add_space(6.0);
                ui.label(RichText::new(e).color(BAD));
            }
            if !p.done {
                ctx.request_repaint_after(std::time::Duration::from_millis(100));
            } else if p.error.is_none() {
                self.page = Page::Done;
            } else {
                self.nav(ui, Some(Page::Target), None);
            }
        }

        fn done_page(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
            ui.heading(RichText::new("Listo").color(ACCENT));
            ui.label(format!("{APP} está instalado en {}.", self.target));
            ui.add_space(4.0);
            ui.label("Mando de Xbox o compatible. Back + Start abre las opciones del port; Alt+F4 cierra.");
            ui.add_space(10.0);
            ui.horizontal(|ui| {
                if ui.add(egui::Button::new(RichText::new("Jugar ahora").strong()).min_size(egui::vec2(130.0, 32.0))).clicked() {
                    let exe = Path::new(&self.target).join("bbnative.exe");
                    let _ = std::process::Command::new(exe).current_dir(&self.target).spawn();
                    ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                }
                if ui.add(egui::Button::new("Cerrar").min_size(egui::vec2(90.0, 32.0))).clicked() {
                    ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                }
            });
        }

        fn uninstall_page(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
            let u = self.uninstall.as_mut().unwrap();
            ui.heading(format!("Desinstalar {APP}"));
            match &u.result {
                None => {
                    ui.label(format!("Se borra lo instalado en {}. Tu juego y tus DLC no se tocan.", u.dir.display()));
                    ui.checkbox(&mut u.keep_saves, "Conservar mis partidas (carpeta user)");
                    ui.add_space(10.0);
                    ui.horizontal(|ui| {
                        if ui.add(egui::Button::new(RichText::new("Desinstalar").strong()).min_size(egui::vec2(120.0, 32.0))).clicked() {
                            let mut failed = install::remove(&u.dir, !u.keep_saves);
                            failed.extend(unregister());
                            u.result = Some(failed);
                        }
                        if ui.add(egui::Button::new("Cancelar").min_size(egui::vec2(90.0, 32.0))).clicked() {
                            ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                        }
                    });
                }
                Some(failed) => {
                    if failed.is_empty() {
                        line(ui, true, "Desinstalado");
                    }
                    for f in failed {
                        line(ui, false, f);
                    }
                    if ui.button("Cerrar").clicked() {
                        // Setup.exe se borra a sí mismo al salir, con una orden que espera a que se cierre
                        let me = u.dir.join("Setup.exe");
                        let _ = std::process::Command::new("cmd")
                            .args(["/C", "timeout", "/T", "2", "/NOBREAK", ">NUL", "&", "del", "/Q"])
                            .arg(&me)
                            .creation_flags_hidden()
                            .spawn();
                        ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                    }
                }
            }
        }
    }

    trait Hidden { fn creation_flags_hidden(&mut self) -> &mut Self; }
    impl Hidden for std::process::Command {
        fn creation_flags_hidden(&mut self) -> &mut Self {
            use std::os::windows::process::CommandExt;
            self.creation_flags(0x0800_0000) // CREATE_NO_WINDOW
        }
    }

    impl eframe::App for App {
        fn update(&mut self, ctx: &egui::Context, _: &mut eframe::Frame) {
            egui::CentralPanel::default().frame(egui::Frame::central_panel(&ctx.style()).inner_margin(24.0)).show(ctx, |ui| {
                if self.uninstall.is_some() {
                    return self.uninstall_page(ui, ctx);
                }
                match self.page {
                    Page::Welcome => self.welcome(ui),
                    Page::Game => self.game_page(ui),
                    Page::Patch => self.patch_page(ui),
                    Page::Dlc => self.dlc_page(ui),
                    Page::Target => self.target_page(ui),
                    Page::Work => self.work_page(ui, ctx),
                    Page::Done => self.done_page(ui, ctx),
                }
            });
        }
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
            v.extend(known_folder("USERPROFILE", "Desktop"));
        }
        if plan.start_menu {
            v.extend(known_folder("APPDATA", r"Microsoft\Windows\Start Menu\Programs"));
        }
        v
    }

    fn shortcuts(plan: &Plan, p: &Shared) -> Result<(), String> {
        let exe = plan.target.join("bbnative.exe");
        for dir in shortcut_dirs(plan) {
            let mut l = mslnk::ShellLink::new(&exe).map_err(|e| e.to_string())?;
            l.set_working_dir(Some(plan.target.display().to_string()));
            l.set_name(Some(APP.to_string()));
            if plan.target.join("thd.ico").exists() {
                l.set_icon_location(Some(plan.target.join("thd.ico").display().to_string()));
            }
            let at = dir.join(format!("{APP}.lnk"));
            l.create_lnk(&at).map_err(|e| format!("{}: {e}", at.display()))?;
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

    fn unregister() -> Vec<String> {
        let mut failed = Vec::new();
        let dir = std::env::current_exe().ok().and_then(|e| e.parent().map(Path::to_path_buf)).unwrap_or_default();
        if let Ok(list) = std::fs::read_to_string(dir.join("shortcuts.txt")) {
            for l in list.lines().filter(|l| !l.is_empty()) {
                let _ = std::fs::remove_file(l);
            }
            let _ = std::fs::remove_file(dir.join("shortcuts.txt"));
        }
        let hkcu = winreg::RegKey::predef(winreg::enums::HKEY_CURRENT_USER);
        if let Err(e) = hkcu.delete_subkey_all(REG_KEY) {
            failed.push(format!("registro: {e}"));
        }
        failed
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
        let options = eframe::NativeOptions {
            viewport: egui::ViewportBuilder::default()
                .with_title(format!("{APP} {VERSION}"))
                .with_inner_size([720.0, 500.0])
                .with_resizable(false),
            ..Default::default()
        };
        eframe::run_native(APP, options, Box::new(|cc| Ok(Box::new(App::new(cc)))))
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
        return Ok(());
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
