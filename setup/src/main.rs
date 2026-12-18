//! Setup.exe: instalador y lanzador de Moon Presence para jugar Bloodborne en PC desde la copia propia del jugador (docs/INSTALL.md).
#![cfg_attr(windows, windows_subsystem = "windows")]

#[cfg(not(windows))]
fn main() {
    eprintln!("Moon Presence (Setup.exe) es para Windows; en Linux están los binarios check, pack y shaders");
}

#[cfg(windows)]
fn main() -> eframe::Result<()> {
    win::main()
}

#[cfg(windows)]
mod win {
    use eframe::egui::{self, Color32, Pos2, Rect, RichText, Rounding, Stroke, Vec2};
    use std::path::{Path, PathBuf};
    use std::sync::{Arc, Mutex};
    use thd::backup::{self, BackupInfo};
    use thd::check::{self, Eboot};
    use thd::install::{self, Plan, Progress, Shared};
    use thd::settings::{Buttons, Settings, VisualPreset};
    use thd::{art, uninstall, update};

    const BBNATIVE: &[u8] = include_bytes!("../payload/bbnative.exe");
    const BBFXC: &[u8] = include_bytes!("../payload/bbfxc.exe");
    const VERSION: &str = env!("CARGO_PKG_VERSION");
    const APP: &str = "Moon Presence";
    const GAME_NAME: &str = "Bloodborne";
    const REG_KEY: &str = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\MoonPresence";
    const LEGACY_REG_KEY: &str = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\TheHuntersDream";

    const BG: Color32 = Color32::from_rgb(13, 13, 17);
    const SURFACE: Color32 = Color32::from_rgb(21, 21, 27);
    const SURFACE_HI: Color32 = Color32::from_rgb(31, 30, 39);
    const SURFACE_HOVER: Color32 = Color32::from_rgb(43, 41, 54);
    const LINE: Color32 = Color32::from_rgb(52, 50, 62);
    const LINE_GOLD: Color32 = Color32::from_rgb(122, 98, 56);
    const INK: Color32 = Color32::from_rgb(238, 234, 226);
    const MUTED: Color32 = Color32::from_rgb(176, 172, 180);
    const SUBTLE: Color32 = Color32::from_rgb(142, 138, 148);
    const ACCENT: Color32 = Color32::from_rgb(212, 174, 100);
    const ACCENT_BG: Color32 = Color32::from_rgb(54, 44, 26);
    const ACCENT_INK: Color32 = Color32::from_rgb(20, 16, 9);
    const OK: Color32 = Color32::from_rgb(128, 202, 136);
    const WARN: Color32 = Color32::from_rgb(230, 182, 94);
    const BAD: Color32 = Color32::from_rgb(236, 118, 108);

    #[derive(PartialEq, Clone, Copy)]
    enum Page {
        Setup,
        Done,
        Launcher,
        Offer,
        Work,
    }

    #[derive(PartialEq, Clone, Copy)]
    enum Tab {
        Settings = 0,
        Files = 1,
    }

    impl Tab {
        const ALL: [Tab; 2] = [Tab::Settings, Tab::Files];

        fn label(self) -> &'static str {
            match self {
                Tab::Settings => "Ajustes",
                Tab::Files => "Archivos y partidas",
            }
        }

        fn toggle(self) -> Self {
            match self {
                Tab::Settings => Tab::Files,
                Tab::Files => Tab::Settings,
            }
        }
    }

    #[derive(PartialEq, Clone)]
    enum Job {
        Install,
        /// La carpeta y, si se sabe, la versión que ofreció el juego.
        Fetch(PathBuf, Option<String>),
        Apply { dir: PathBuf, reopen: bool },
    }

    impl Job {
        fn updating(&self) -> Option<&Path> {
            match self {
                Job::Install => None,
                Job::Fetch(dir, _) | Job::Apply { dir, .. } => Some(dir),
            }
        }
    }

    #[derive(Debug, PartialEq, Clone, Copy)]
    enum Slot {
        Game,
        Patch,
        Dlc,
    }

    #[derive(Default, Clone, Copy)]
    struct PadSnapshot {
        connected: bool,
        buttons: u16,
    }

    const XINPUT_UP: u16 = 0x0001;
    const XINPUT_DOWN: u16 = 0x0002;
    const XINPUT_LEFT: u16 = 0x0004;
    const XINPUT_RIGHT: u16 = 0x0008;
    const XINPUT_START: u16 = 0x0010;
    const XINPUT_LB: u16 = 0x0100;
    const XINPUT_RB: u16 = 0x0200;
    const XINPUT_A: u16 = 0x1000;

    fn spawn_pad_poller(ctx: egui::Context) -> Arc<Mutex<PadSnapshot>> {
        let state = Arc::new(Mutex::new(PadSnapshot::default()));
        let shared = state.clone();
        std::thread::spawn(move || {
            use windows_sys::Win32::System::LibraryLoader::{GetProcAddress, LoadLibraryW};
            #[repr(C)]
            #[derive(Default)]
            struct XInputGamepad {
                buttons: u16,
                lt: u8,
                rt: u8,
                lx: i16,
                ly: i16,
                rx: i16,
                ry: i16,
            }
            #[repr(C)]
            #[derive(Default)]
            struct XInputState {
                packet: u32,
                pad: XInputGamepad,
            }
            type GetStateFn = unsafe extern "system" fn(u32, *mut XInputState) -> u32;

            let wide = |s: &str| s.encode_utf16().chain([0]).collect::<Vec<u16>>();
            let get_fn: Option<GetStateFn> = unsafe {
                let mut h = LoadLibraryW(wide("xinput1_4.dll").as_ptr());
                if h.is_null() {
                    h = LoadLibraryW(wide("xinput9_1_0.dll").as_ptr());
                }
                if h.is_null() {
                    None
                } else {
                    GetProcAddress(h, b"XInputGetState\0".as_ptr()).map(|f| core::mem::transmute(f))
                }
            };
            let Some(get_state) = get_fn else { return };
            let mut active_slot: Option<u32> = None;
            let mut prev = (false, 0u16);
            loop {
                let mut raw = XInputState::default();
                let mut connected = false;
                if let Some(slot) = active_slot {
                    if unsafe { get_state(slot, &mut raw) } == 0 {
                        connected = true;
                    } else {
                        active_slot = None;
                    }
                }
                if active_slot.is_none() {
                    for slot in 0..4 {
                        if unsafe { get_state(slot, &mut raw) } == 0 {
                            active_slot = Some(slot);
                            connected = true;
                            break;
                        }
                    }
                }
                let mut buttons = if connected { raw.pad.buttons } else { 0 };
                if connected {
                    const DEAD: i16 = 16_000;
                    if raw.pad.ly > DEAD {
                        buttons |= XINPUT_UP;
                    } else if raw.pad.ly < -DEAD {
                        buttons |= XINPUT_DOWN;
                    }
                    if raw.pad.lx < -DEAD {
                        buttons |= XINPUT_LEFT;
                    } else if raw.pad.lx > DEAD {
                        buttons |= XINPUT_RIGHT;
                    }
                }
                let now = (connected, buttons);
                if now != prev {
                    prev = now;
                    *shared.lock().unwrap() = PadSnapshot { connected, buttons };
                    ctx.request_repaint();
                }
                std::thread::sleep(std::time::Duration::from_millis(if connected { 20 } else { 900 }));
            }
        });
        state
    }

    struct Uninstall {
        dir: PathBuf,
        keep: bool,
        result: Option<Result<uninstall::Removed, Vec<String>>>,
        /// Borrando, en otro hilo: la ventana sigue viva y lo dice (#138).
        busy: Option<Arc<Mutex<Option<Result<uninstall::Removed, Vec<String>>>>>>,
    }

    impl Uninstall {
        fn new(dir: PathBuf) -> Self {
            Uninstall { dir, keep: true, result: None, busy: None }
        }

        fn remove(dir: &Path, keep: bool) -> Result<uninstall::Removed, Vec<String>> {
            let me = std::env::current_exe().unwrap_or_default();
            let r = uninstall::remove(dir, &me, keep, &|dir| {
                let _ = uninstall::unregister(LEGACY_REG_KEY, dir);
                uninstall::unregister(REG_KEY, dir)
            });
            if r.as_ref().is_ok_and(|r| r.me_left) {
                *ERASE.lock().unwrap() = Some(me);
            }
            r
        }

        /// `Setup.exe --uninstall --quiet`: sin ventana, aquí mismo.
        fn run(&mut self) {
            self.result = Some(Self::remove(&self.dir, self.keep));
        }

        /// Desde la ventana: borra en otro hilo y la despierta al acabar.
        fn start(&mut self, ctx: &egui::Context) {
            let slot = Arc::new(Mutex::new(None));
            self.busy = Some(slot.clone());
            self.result = None;
            let (dir, keep, ctx) = (self.dir.clone(), self.keep, ctx.clone());
            diag::log(&format!("Desinstalar {dir:?} (conservar partidas: {keep})"));
            std::thread::spawn(move || {
                let r = Self::remove(&dir, keep);
                diag::log(&format!("desinstalado: {:?}", r.as_ref().map(|r| r.left.len())));
                *slot.lock().unwrap() = Some(r);
                ctx.request_repaint();
            });
        }

        /// Recoge el resultado si el hilo ya acabó. Devuelve si sigue borrando.
        fn poll(&mut self) -> bool {
            let Some(slot) = &self.busy else { return false };
            let done = slot.lock().unwrap().take();
            match done {
                Some(r) => {
                    self.result = Some(r);
                    self.busy = None;
                    false
                }
                None => true,
            }
        }
    }

    static ERASE: Mutex<Option<PathBuf>> = Mutex::new(None);

    /// Registro de la ventana en %TEMP%\moon-presence-setup.log: qué se eligió, qué se pulsó y, con el vigía, cuándo y en qué
    /// paso se para la ventana. Una instalación que se congela no deja nada en su carpeta; esto sí (#138).
    mod diag {
        use std::io::Write;
        use std::sync::atomic::{AtomicU64, Ordering};
        use std::sync::Mutex;
        use std::time::Instant;

        static START: Mutex<Option<Instant>> = Mutex::new(None);
        static BEAT: AtomicU64 = AtomicU64::new(0);
        pub static PAGE: Mutex<&'static str> = Mutex::new("");
        pub static WORK: Mutex<Option<thd::install::Shared>> = Mutex::new(None);

        fn ms() -> u64 {
            START.lock().unwrap().get_or_insert_with(Instant::now).elapsed().as_millis() as u64
        }

        pub fn log(msg: &str) {
            let path = std::env::temp_dir().join("moon-presence-setup.log");
            if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(path) {
                let _ = writeln!(f, "{:>8.1} s  {msg}", ms() as f64 / 1000.0);
            }
        }

        /// Cada cuadro de la ventana.
        pub fn beat() {
            BEAT.store(ms(), Ordering::Relaxed);
        }

        fn step() -> String {
            WORK.lock().unwrap().as_ref().map(|p| p.lock().map(|g| format!("{} ({:.0} %)", g.step, g.fraction * 100.0)).unwrap_or_default()).unwrap_or_default()
        }

        /// Mira cada 0,5 s si la ventana sigue dibujando: si lleva más de 2 s sin hacerlo, lo anota, y otra vez al volver.
        pub fn watch() {
            let _ = std::fs::remove_file(std::env::temp_dir().join("moon-presence-setup.log"));
            log(&format!("{} {}", super::APP, super::VERSION));
            beat();
            std::thread::spawn(|| {
                let mut stalled = false;
                loop {
                    std::thread::sleep(std::time::Duration::from_millis(500));
                    let late = ms().saturating_sub(BEAT.load(Ordering::Relaxed));
                    if late > 2000 && !stalled {
                        stalled = true;
                        log(&format!("VENTANA PARADA en «{}»; trabajo: {}", PAGE.lock().unwrap(), step()));
                    } else if late <= 2000 && stalled {
                        stalled = false;
                        log(&format!("la ventana vuelve; trabajo: {}", step()));
                    }
                }
            });
        }
    }

    struct Status {
        text: String,
        color: Color32,
    }

    struct Toast {
        text: String,
        color: Color32,
    }

    struct App {
        page: Page,
        tab: Tab,
        game: String,
        game_check: Option<check::Game>,
        patch: String,
        patch_check: Option<Eboot>,
        dlc: String,
        dlc_found: Option<(Vec<check::Dlc>, Vec<String>)>,
        target: String,
        desktop: bool,
        progress: Option<Shared>,
        uninstall: Option<Uninstall>,
        notice: Option<String>,
        toast: Option<Toast>,
        details: bool,
        job: Job,
        installed: Option<(PathBuf, String)>,
        offer: String,
        /// Tras actualizar desde el aviso: Some(Some(versión nueva)) o Some(None) si ya estaba al día.
        updated: Option<Option<String>>,
        remote_update: Arc<Mutex<Option<String>>>,
        update_checked: bool,
        settings: Settings,
        monitors: i32,
        backups: Vec<BackupInfo>,
        confirm_restore: Option<BackupInfo>,
        hero_cache: Option<(String, Option<egui::TextureHandle>)>,
        poster_cache: Option<(String, Option<egui::TextureHandle>)>,
        pad_state: Arc<Mutex<PadSnapshot>>,
        prev_pad_buttons: u16,
        pad_row: usize,
    }

    fn shell_folder(name: &str, fallback: &str) -> PathBuf {
        let hkcu = winreg::RegKey::predef(winreg::enums::HKEY_CURRENT_USER);
        hkcu.open_subkey(r"Software\Microsoft\Windows\CurrentVersion\Explorer\Shell Folders")
            .and_then(|k| k.get_value::<String, _>(name))
            .map(PathBuf::from)
            .unwrap_or_else(|_| PathBuf::from(std::env::var("USERPROFILE").unwrap_or_else(|_| "C:\\".into())).join(fallback))
    }

    fn own_folder(dir: &str) -> String {
        let d = dir.trim().trim_end_matches(['\\', '/']);
        let keep_as_is = d.is_empty()
            || Path::new(d).file_name().is_some_and(|n| {
                let s = n.to_string_lossy();
                s.eq_ignore_ascii_case(APP) || s.eq_ignore_ascii_case("The Hunter's Dream")
            });
        if keep_as_is {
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

    fn monitor_count() -> i32 {
        unsafe { windows_sys::Win32::UI::WindowsAndMessaging::GetSystemMetrics(80) }.clamp(1, 16)
    }

    fn open_in_shell(path: &Path) {
        let _ = std::process::Command::new("explorer").arg(path).spawn();
    }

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
        let pkg = std::fs::read_dir(&dir)
            .ok()?
            .flatten()
            .any(|e| e.path().extension().is_some_and(|x| x.eq_ignore_ascii_case("pkg")));
        pkg.then_some((Slot::Dlc, dir))
    }

    fn fonts(ctx: &egui::Context) {
        let dir = Path::new(&std::env::var("WINDIR").unwrap_or_else(|_| "C:\\Windows".into())).join("Fonts");
        let mut f = egui::FontDefinitions::default();
        if let (Ok(regular), Ok(semi)) = (std::fs::read(dir.join("segoeui.ttf")), std::fs::read(dir.join("seguisb.ttf"))) {
            f.font_data.insert("segoe".into(), egui::FontData::from_owned(regular));
            f.font_data.insert("segoe-semi".into(), egui::FontData::from_owned(semi));
            f.families.get_mut(&egui::FontFamily::Proportional).unwrap().insert(0, "segoe".into());
            let mut semi_family = vec!["segoe-semi".to_string()];
            semi_family.extend(f.families[&egui::FontFamily::Proportional].iter().cloned());
            f.families.insert(egui::FontFamily::Name("semi".into()), semi_family);
        } else {
            let fallback = f.families[&egui::FontFamily::Proportional].clone();
            f.families.insert(egui::FontFamily::Name("semi".into()), fallback);
        }

        let serif_bytes = ["constanb.ttf", "constan.ttf", "palab.ttf", "pala.ttf", "georgiab.ttf", "georgia.ttf"]
            .into_iter()
            .find_map(|name| std::fs::read(dir.join(name)).ok());
        let mut serif_family = Vec::new();
        if let Some(bytes) = serif_bytes {
            f.font_data.insert("display-serif".into(), egui::FontData::from_owned(bytes));
            serif_family.push("display-serif".to_string());
        }
        serif_family.extend(f.families[&egui::FontFamily::Name("semi".into())].iter().cloned());
        f.families.insert(egui::FontFamily::Name("serif".into()), serif_family);
        ctx.set_fonts(f);
    }

    fn semi() -> egui::FontFamily {
        egui::FontFamily::Name("semi".into())
    }

    fn serif() -> egui::FontFamily {
        egui::FontFamily::Name("serif".into())
    }

    fn strong(text: impl Into<String>, size: f32) -> RichText {
        RichText::new(text).family(semi()).size(size).color(INK)
    }

    fn display_title(text: impl Into<String>, size: f32) -> RichText {
        RichText::new(text).family(serif()).size(size).color(INK)
    }

    fn stroke(w: f32, c: Color32) -> Stroke {
        Stroke::new(w, c)
    }

    fn primary(ui: &mut egui::Ui, enabled: bool, label: &str, width: f32) -> bool {
        let text = RichText::new(label).family(semi()).size(15.0).color(if enabled { ACCENT_INK } else { SUBTLE });
        let b = egui::Button::new(text)
            .fill(if enabled { ACCENT } else { SURFACE_HI })
            .stroke(Stroke::NONE)
            .rounding(Rounding::same(6.0))
            .min_size(egui::vec2(width, 40.0));
        ui.add_enabled(enabled, b).on_hover_cursor(egui::CursorIcon::PointingHand).clicked()
    }

    /// Fila alineada a la derecha con alto fijo. `with_layout` a secas, dentro de una columna, ocupa todo el alto que queda (#130).
    fn right_row<R>(ui: &mut egui::Ui, height: f32, add: impl FnOnce(&mut egui::Ui) -> R) -> R {
        let size = Vec2::new(ui.available_width(), height);
        ui.allocate_ui_with_layout(size, egui::Layout::right_to_left(egui::Align::Center), add).inner
    }

    /// Ancho de los botones de las pantallas de un solo paso.
    const POSTER_W: f32 = 320.0;

    fn poster_text(ui: &mut egui::Ui, title: &str, text: &str) {
        ui.label(display_title(title, 28.0));
        ui.add_space(2.0);
        ui.add(egui::Label::new(RichText::new(text).size(13.5).color(INK)).wrap());
        ui.add_space(14.0);
    }

    /// Dos botones iguales que juntos miden lo que uno principal.
    fn button_pair(ui: &mut egui::Ui, add: impl FnOnce(&mut egui::Ui, f32)) {
        ui.allocate_ui_with_layout(Vec2::new(POSTER_W, 40.0), egui::Layout::left_to_right(egui::Align::Center), |ui| {
            ui.spacing_mut().item_spacing.x = 8.0;
            add(ui, (POSTER_W - 8.0) * 0.5);
        });
    }

    fn secondary(ui: &mut egui::Ui, label: &str, width: f32) -> bool {
        let b = egui::Button::new(RichText::new(label).size(13.5).color(INK))
            .fill(SURFACE_HI)
            .stroke(stroke(1.0, LINE))
            .rounding(Rounding::same(6.0))
            .min_size(egui::vec2(width, 32.0));
        ui.add(b).on_hover_cursor(egui::CursorIcon::PointingHand).clicked()
    }

    fn ghost_button(ui: &mut egui::Ui, label: &str, color: Color32) -> bool {
        let b = egui::Button::new(RichText::new(label).size(13.0).color(color))
            .fill(SURFACE_HI)
            .stroke(Stroke::NONE)
            .rounding(Rounding::same(6.0))
            .min_size(egui::vec2(0.0, 29.0));
        ui.add(b).on_hover_cursor(egui::CursorIcon::PointingHand).clicked()
    }

    /// Píldora de estado verificada en la cabecera.
    fn checked_badge(ui: &mut egui::Ui, text: &str) {
        egui::Frame::none()
            .fill(Color32::from_rgba_unmultiplied(32, 62, 38, 145))
            .stroke(stroke(1.0, Color32::from_rgba_unmultiplied(128, 202, 136, 95)))
            .rounding(Rounding::same(12.0))
            .inner_margin(egui::Margin::symmetric(10.0, 3.0))
            .show(ui, |ui| {
                ui.label(RichText::new(format!("✔  {text}")).family(semi()).size(11.5).color(OK));
            });
    }

    /// Grupo limpio: título arriba y opciones planas debajo, sin bordes de selección ni cajas anidadas.
    fn option_group<T: Copy + PartialEq>(
        ui: &mut egui::Ui,
        title: &str,
        current: T,
        options: &[(T, &str)],
        pad_focused: bool,
    ) -> Option<T> {
        let mut chosen = None;
        ui.vertical(|ui| {
            let label_text = if pad_focused { format!("› {title}") } else { title.to_string() };
            let label_col = if pad_focused { ACCENT } else { INK };
            ui.label(RichText::new(label_text).family(semi()).size(13.5).color(label_col));
            ui.add_space(4.0);
            ui.horizontal_wrapped(|ui| {
                ui.spacing_mut().item_spacing = Vec2::new(6.0, 6.0);
                for &(val, label) in options {
                    let active = val == current;
                    let fill = if active { ACCENT } else { SURFACE_HI };
                    let fg = if active { ACCENT_INK } else { MUTED };
                    let btn = egui::Button::new(
                        RichText::new(label)
                            .family(if active { semi() } else { egui::FontFamily::Proportional })
                            .size(13.0)
                            .color(fg),
                    )
                    .fill(fill)
                    .stroke(Stroke::NONE)
                    .rounding(Rounding::same(6.0))
                    .min_size(Vec2::new(68.0, 29.0));
                    let resp = ui.add(btn).on_hover_cursor(egui::CursorIcon::PointingHand);
                    if resp.clicked() && !active {
                        chosen = Some(val);
                    }
                }
            });
        });
        chosen
    }

    /// Cuadrilátero con degradado suave por vértices (para fundir la imagen de cabecera sin cortes).
    fn paint_gradient_rect(painter: &egui::Painter, rect: Rect, top_left: Color32, top_right: Color32, bot_left: Color32, bot_right: Color32) {
        let mut mesh = egui::Mesh::default();
        let i0 = mesh.vertices.len() as u32;
        mesh.colored_vertex(rect.left_top(), top_left);
        mesh.colored_vertex(rect.right_top(), top_right);
        mesh.colored_vertex(rect.right_bottom(), bot_right);
        mesh.colored_vertex(rect.left_bottom(), bot_left);
        mesh.add_triangle(i0, i0 + 1, i0 + 2);
        mesh.add_triangle(i0, i0 + 2, i0 + 3);
        painter.add(egui::Shape::mesh(mesh));
    }

    impl App {
        fn new(cc: &eframe::CreationContext) -> Self {
            diag::watch();
            fonts(&cc.egui_ctx);
            let mut style = (*cc.egui_ctx.style()).clone();
            let mut v = egui::Visuals::dark();
            v.panel_fill = BG;
            v.window_fill = SURFACE;
            v.extreme_bg_color = BG;
            v.override_text_color = Some(INK);
            v.selection.bg_fill = ACCENT.linear_multiply(0.35);
            v.selection.stroke = Stroke::NONE;
            v.hyperlink_color = ACCENT;
            v.widgets.inactive.bg_fill = SURFACE_HI;
            v.widgets.inactive.weak_bg_fill = SURFACE_HI;
            v.widgets.inactive.bg_stroke = Stroke::NONE;
            v.widgets.hovered.bg_fill = SURFACE_HOVER;
            v.widgets.hovered.weak_bg_fill = SURFACE_HOVER;
            v.widgets.hovered.bg_stroke = Stroke::NONE;
            v.widgets.active.bg_fill = SURFACE_HOVER;
            v.widgets.active.weak_bg_fill = SURFACE_HOVER;
            v.widgets.active.bg_stroke = Stroke::NONE;
            style.visuals = v;
            style.spacing.item_spacing = egui::vec2(8.0, 6.0);
            style.spacing.button_padding = egui::vec2(14.0, 5.0);
            style.spacing.interact_size.y = 28.0;
            for (t, f) in style.text_styles.iter_mut() {
                f.size = match t {
                    egui::TextStyle::Heading => 24.0,
                    egui::TextStyle::Small => 12.5,
                    egui::TextStyle::Button => 13.5,
                    _ => 13.5,
                };
            }
            cc.egui_ctx.set_style(style);

            let args: Vec<String> = std::env::args().collect();
            let uninstall = (args.get(1).map(String::as_str) == Some("--uninstall")).then(|| Uninstall::new(own_dir()));
            let pad_state = spawn_pad_poller(cc.egui_ctx.clone());

            let mut app = App {
                page: Page::Setup,
                tab: Tab::Settings,
                game: String::new(),
                game_check: None,
                patch: String::new(),
                patch_check: None,
                dlc: String::new(),
                dlc_found: None,
                target: default_target(),
                desktop: true,
                progress: None,
                uninstall,
                notice: None,
                toast: None,
                details: false,
                job: Job::Install,
                installed: None,
                offer: String::new(),
                updated: None,
                remote_update: Arc::new(Mutex::new(None)),
                update_checked: false,
                settings: Settings::default(),
                monitors: monitor_count(),
                backups: Vec::new(),
                confirm_restore: None,
                hero_cache: None,
                poster_cache: None,
                pad_state,
                prev_pad_buttons: 0,
                pad_row: 0,
            };

            if app.uninstall.is_some() {
                app.art_from(&own_dir());
            }
            match args.get(1).map(String::as_str) {
                Some("--update") => app.start_update(Job::Fetch(own_dir(), args.get(2).cloned()), &cc.egui_ctx),
                Some("--offer") if args.len() > 2 => {
                    app.load_installed_context(&own_dir());
                    app.offer = args[2].clone();
                    app.page = Page::Offer;
                }
                Some("--apply") if args.len() > 4 && args[3] == "--shaders-from" => {
                    *SHADERS_FROM.lock().unwrap() = Some(PathBuf::from(&args[4]));
                    app.start_update(Job::Apply { dir: PathBuf::from(&args[2]), reopen: false }, &cc.egui_ctx);
                }
                Some("--apply") if args.len() > 2 => app.start_update(Job::Apply { dir: PathBuf::from(&args[2]), reopen: true }, &cc.egui_ctx),
                None => {
                    app.installed = detect_installed();
                    if let Some((dir, _)) = app.installed.clone() {
                        app.enter_launcher(&dir, &cc.egui_ctx);
                    }
                }
                _ => {}
            }

            if args.get(1).map(String::as_str) == Some("--preview") {
                if let Some(g) = args.get(2).filter(|s| !s.is_empty()) {
                    app.set(Slot::Game, g.clone());
                }
                if let Some(d) = args.get(3).filter(|s| !s.is_empty()) {
                    app.set(Slot::Dlc, d.clone());
                }
                match args.get(4).map(String::as_str) {
                    Some("work") => {
                        let p = Progress {
                            fraction: 0.42,
                            step: "Compilando los shaders para tu tarjeta gráfica (game)".into(),
                            log: vec![
                                "Comprobando el juego".into(),
                                "Empaquetando el código del juego (eboot)".into(),
                                "Traduciendo los shaders del juego".into(),
                                "  game: 4376 traducidos".into(),
                            ],
                            ..Default::default()
                        };
                        app.progress = Some(Arc::new(Mutex::new(p)));
                        app.page = Page::Work;
                    }
                    Some("done") => {
                        app.installed = Some((PathBuf::from(&app.target), VERSION.into()));
                        app.page = Page::Done;
                    }
                    Some("launcher") | Some("image") => {
                        app.installed = Some((PathBuf::from(&app.target), VERSION.into()));
                        app.tab = Tab::Settings;
                        app.page = Page::Launcher;
                    }
                    Some("files") => {
                        app.installed = Some((PathBuf::from(&app.target), VERSION.into()));
                        app.tab = Tab::Files;
                        app.page = Page::Launcher;
                    }
                    Some("finish") => {
                        // El paso de «instalando» a «listo», como en una instalación de verdad: el hilo termina y no avisa (#130).
                        let p = Arc::new(Mutex::new(Progress { fraction: 0.97, step: "Registrando la instalación en Windows".into(), ..Default::default() }));
                        if let Some(dir) = args.get(5) {
                            app.target = dir.clone();
                        }
                        app.progress = Some(p.clone());
                        app.page = Page::Work;
                        std::thread::spawn(move || {
                            std::thread::sleep(std::time::Duration::from_secs(4));
                            let mut g = p.lock().unwrap();
                            g.fraction = 1.0;
                            g.done = true;
                        });
                    }
                    // Una instalación de verdad en la carpeta args[5], sin accesos ni registro de Windows: para medir la ventana (#138).
                    Some("install") if args.len() > 5 => {
                        TRIAL.store(true, std::sync::atomic::Ordering::Relaxed);
                        app.target = args[5].clone();
                        app.start_install();
                    }
                    // Como pulsar Desinstalar en la carpeta args[5]: para medir que la ventana no se para mientras borra (#138).
                    Some("uninstall-now") if args.len() > 5 => {
                        let mut u = Uninstall::new(PathBuf::from(&args[5]));
                        u.start(&cc.egui_ctx);
                        app.uninstall = Some(u);
                    }
                    Some("failed") => {
                        app.progress = Some(Arc::new(Mutex::new(Progress {
                            fraction: 0.42,
                            step: "Compilando los shaders para tu tarjeta gráfica (game)".into(),
                            log: (1..=12).map(|i| format!("línea {i} del registro")).collect(),
                            done: true,
                            error: Some("No hay espacio suficiente en el disco.".into()),
                            version: None,
                        })));
                        app.page = Page::Work;
                    }
                    // Como si se soltara args[6] en el lanzador de la instalación args[5].
                    Some("drop") if args.len() > 6 => {
                        let dir = PathBuf::from(&args[5]);
                        app.installed = Some((dir.clone(), VERSION.into()));
                        app.load_installed_context(&dir);
                        app.page = Page::Launcher;
                        app.dropped_installed(Path::new(&args[6]));
                    }
                    Some("uninstall") => app.uninstall = Some(Uninstall::new(PathBuf::from(&app.target))),
                    Some("uninstalled") => {
                        let removed = uninstall::Removed { left: Vec::new(), me_left: false };
                        app.uninstall = Some(Uninstall { result: Some(Ok(removed)), ..Uninstall::new(PathBuf::from(&app.target)) });
                    }
                    Some("offer") => {
                        app.offer = "0.5.8".into();
                        app.page = Page::Offer;
                    }
                    Some("updated") => {
                        app.updated = Some(Some("0.5.8".into()));
                        app.page = Page::Done;
                    }
                    _ => {}
                }
            }
            app
        }

        fn load_installed_context(&mut self, dir: &Path) {
            self.target = dir.display().to_string();
            self.settings = Settings::load(&dir.join("settings.ini"));
            self.backups = backup::list_backups(dir);
            if let Ok(plan) = update::plan_of(dir) {
                self.set(Slot::Game, plan.game.display().to_string());
                if let Some(p) = plan.patch {
                    self.set(Slot::Patch, p.display().to_string());
                } else {
                    self.patch.clear();
                    self.patch_check = None;
                }
                if let Some(d) = plan.dlc {
                    self.set(Slot::Dlc, d.display().to_string());
                } else {
                    self.dlc.clear();
                    self.dlc_found = None;
                }
            }
        }

        fn enter_launcher(&mut self, dir: &Path, ctx: &egui::Context) {
            self.load_installed_context(dir);
            self.page = Page::Launcher;
            self.look_for_updates(ctx);
        }

        fn look_for_updates(&mut self, ctx: &egui::Context) {
            if self.settings.updates && !self.update_checked {
                self.update_checked = true;
                let slot = self.remote_update.clone();
                let ctx = ctx.clone();
                std::thread::spawn(move || {
                    if let Ok(r) = update::latest() {
                        if update::newer(&r.version, VERSION) {
                            *slot.lock().unwrap() = Some(r.version);
                            ctx.request_repaint();
                        }
                    }
                });
            }
        }

        /// El trabajo acabó bien: pasa a lo siguiente. Se llama antes de dibujar, nunca a mitad de una página: hacerlo ahí dejaba el
        /// cuerpo negro hasta mover el ratón, y releer el juego y los DLC paraba la ventana (#130).
        fn finish_work(&mut self, ctx: &egui::Context) {
            let done = self.progress.as_ref().is_some_and(|p| {
                let g = p.lock().unwrap();
                g.done && g.error.is_none()
            });
            if self.page != Page::Work || !done {
                return;
            }
            let dir = self.job.updating().map(Path::to_path_buf).unwrap_or_else(|| PathBuf::from(&self.target));
            self.installed = Some((dir.clone(), VERSION.to_string()));
            if self.game_check.is_some() {
                self.target = dir.display().to_string();
                self.settings = Settings::load(&dir.join("settings.ini"));
                self.backups = backup::list_backups(&dir);
            } else {
                self.load_installed_context(&dir);
            }
            self.look_for_updates(ctx);
            if matches!(self.job, Job::Install) {
                self.page = Page::Done;
            } else if matches!(self.job, Job::Fetch(..)) {
                // Una sola ventana de principio a fin: al terminar, jugar o cerrar. Antes se abría el juego solo, también cuando no
                // había nada que actualizar, y el jugador volvía a ver el aviso dentro.
                self.updated = self.progress.as_ref().map(|p| p.lock().unwrap().version.clone());
                self.page = Page::Done;
            } else {
                self.page = Page::Launcher;
                self.toast = Some(Toast { text: format!("✔ Todo al día: versión {VERSION}."), color: OK });
            }
        }

        /// De dónde sacar el arte cuando se entra directo a actualizar o a desinstalar, sin volver a comprobar el juego.
        fn art_from(&mut self, dir: &Path) {
            if self.game.is_empty() {
                if let Ok(plan) = update::plan_of(dir) {
                    self.game = plan.game.display().to_string();
                    self.patch = plan.patch.map(|p| p.display().to_string()).unwrap_or_default();
                }
            }
        }

        fn save_settings(&mut self) {
            let path = Path::new(&self.target).join("settings.ini");
            if let Err(e) = self.settings.save(&path) {
                self.toast = Some(Toast { text: format!("No se pudieron guardar los ajustes: {e}"), color: BAD });
            }
        }

        fn set(&mut self, slot: Slot, path: String) {
            let p = Path::new(&path);
            let name = match slot { Slot::Game => "juego", Slot::Patch => "1.09", Slot::Dlc => "DLC" };
            diag::log(&format!("elegido {name}: {path:?}"));
            match slot {
                Slot::Game => self.game_check = Some(check::check_game(p)),
                Slot::Patch => {
                    let eb = p.join("eboot.bin");
                    self.patch_check = Some(if eb.exists() {
                        check::check_eboot(&eb)
                    } else {
                        Eboot::Unreadable("no hay eboot.bin en esa carpeta".into())
                    });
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

        fn persist_routes(&mut self, msg: &str) {
            let dir = PathBuf::from(&self.target);
            let patch = (!self.game_is_109() && !self.patch.is_empty()).then(|| Path::new(self.patch.as_str()));
            let dlc = (!self.dlc.is_empty()).then(|| Path::new(self.dlc.as_str()));
            match update::save_routes(&dir, Path::new(&self.game), patch, dlc) {
                Ok(plan) => {
                    icons(&plan);
                    self.toast = Some(Toast { text: msg.to_string(), color: OK });
                }
                Err(e) => {
                    self.toast = Some(Toast { text: e, color: BAD });
                }
            }
        }

        fn game_is_109(&self) -> bool {
            self.game_check.as_ref().is_some_and(|g| g.ok() && g.eboot == Eboot::Ok109)
        }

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
                start_menu: true,  // siempre, como cualquier programa; no es una opción porque parecía que lo anclaba (#130)
            }
        }

        fn start_install(&mut self) {
            self.target = own_folder(&self.target);
            let shared: Shared = Arc::new(Mutex::new(Progress::default()));
            self.progress = Some(shared.clone());
            self.job = Job::Install;
            let plan = self.plan();
            *diag::WORK.lock().unwrap() = Some(shared.clone());
            diag::log(&format!("Instalar: destino {:?}, juego {:?}, 1.09 {:?}, DLC {:?}", plan.target, plan.game, plan.patch, plan.dlc));
            let initial_settings = self.settings.clone();
            std::thread::spawn(move || {
                let steps: [(&str, f32, &dyn Fn(&Plan, &Shared) -> Result<(), String>); 4] = [
                    ("Copiando el programa y los iconos", 1.0, &copy_program),
                    ("Preparando los shaders para tu tarjeta gráfica", 20.0, &crate::shaders_step),
                    ("Creando los accesos directos", 0.5, &shortcuts),
                    ("Registrando la instalación en Windows", 0.5, &register),
                ];
                let r = install::run(&plan, &shared, &steps).and_then(|_| {
                    let s_path = plan.target.join("settings.ini");
                    if !s_path.exists() {
                        initial_settings.save(&s_path)?;
                    }
                    Ok(())
                });
                diag::log(&format!("instalación terminada: {:?}", r));
                let mut g = shared.lock().unwrap();
                g.done = true;
                if let Err(e) = r {
                    g.log.push(format!("Error: {e}"));
                    g.error = Some(e);
                }
            });
            self.page = Page::Work;
        }

        fn start_update(&mut self, job: Job, ctx: &egui::Context) {
            let shared: Shared = Arc::new(Mutex::new(Progress { step: "Preparando".into(), ..Default::default() }));
            self.progress = Some(shared.clone());
            self.job = job.clone();
            if let Some(dir) = job.updating() {
                self.art_from(dir);
            }
            self.page = Page::Work;
            self.details = false;
            let ctx = ctx.clone();
            std::thread::spawn(move || {
                let r = match &job {
                    Job::Fetch(dir, wanted) => fetch(dir, wanted.as_deref(), &shared),
                    Job::Apply { dir, reopen } => apply(dir, &shared, false).and_then(|_| if *reopen { open_game(dir).map(|_| true) } else { Ok(false) }),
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
                        let _ = writeln!(f, "== {APP} {VERSION}\n{}", g.log.join("\n"));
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

        fn hero_texture(&mut self, ctx: &egui::Context) -> Option<egui::TextureHandle> {
            const TEX_W: usize = 1280;
            const TEX_H: usize = 320;
            let key = format!("{}|{}", self.game, self.patch);
            if self.hero_cache.as_ref().is_none_or(|(k, _)| k != &key) {
                let tex = (!self.game.is_empty())
                    .then(|| {
                        let patch = (!self.patch.is_empty()).then(|| Path::new(self.patch.as_str()));
                        let rgba = art::load_hero_backdrop(Path::new(&self.game), patch, TEX_W, TEX_H, 0.52)?;
                        let img = egui::ColorImage::from_rgba_unmultiplied([TEX_W, TEX_H], &rgba);
                        Some(ctx.load_texture("hero-backdrop", img, egui::TextureOptions::LINEAR))
                    })
                    .flatten();
                self.hero_cache = Some((key, tex));
            }
            self.hero_cache.as_ref().and_then(|(_, t)| t.clone())
        }

        fn draw_hero(&mut self, ui: &mut egui::Ui, ctx: &egui::Context, pad_connected: bool) {
            let is_launcher = self.page == Page::Launcher && self.uninstall.is_none();
            let (title, sub) = if is_launcher { (APP, "") } else { ("Instalar Bloodborne", "A partir de tu copia volcada de PS4.") };
            let height = if is_launcher { 128.0 } else { 90.0 };
            let width = ui.available_width();
            let (rect, _) = ui.allocate_exact_size(Vec2::new(width, height), egui::Sense::hover());

            ui.painter().rect_filled(rect, Rounding::ZERO, SURFACE);
            if let Some(tex) = self.hero_texture(ctx) {
                // Recorte proporcional dinámico para que al redimensionar o maximizar la ventana nunca se estire la imagen
                let tex_aspect = 1280.0 / 320.0;
                let rect_aspect = (rect.width() / rect.height().max(1.0)).max(0.5);
                let uv = if rect_aspect >= tex_aspect {
                    let v_span = (tex_aspect / rect_aspect).clamp(0.25, 1.0);
                    let v0 = ((1.0 - v_span) * 0.35).clamp(0.0, 1.0 - v_span);
                    Rect::from_min_max(Pos2::new(0.0, v0), Pos2::new(1.0, v0 + v_span))
                } else {
                    let u_span = (rect_aspect / tex_aspect).clamp(0.25, 1.0);
                    let u0 = (1.0 - u_span) * 0.5;
                    Rect::from_min_max(Pos2::new(u0, 0.0), Pos2::new(u0 + u_span, 1.0))
                };
                let painter = ui.painter().with_clip_rect(rect);
                painter.image(tex.id(), rect, uv, Color32::WHITE);

                // Fundido lateral izquierdo (lectura limpia del título) y fundido inferior hacia el panel BG
                let left_fade = Rect::from_min_max(rect.min, Pos2::new(rect.left() + rect.width() * 0.62, rect.bottom()));
                let bg_solid = Color32::from_rgba_unmultiplied(13, 13, 17, 235);
                let bg_clear = Color32::from_rgba_unmultiplied(13, 13, 17, 0);
                paint_gradient_rect(&painter, left_fade, bg_solid, bg_clear, bg_solid, bg_clear);

                let bot_fade = Rect::from_min_max(Pos2::new(rect.left(), rect.bottom() - 46.0), rect.max);
                let bg_full = BG;
                paint_gradient_rect(&painter, bot_fade, bg_clear, bg_clear, bg_full, bg_full);
            }

            ui.painter().line_segment(
                [Pos2::new(rect.left(), rect.bottom() - 1.0), Pos2::new(rect.right(), rect.bottom() - 1.0)],
                stroke(1.0, LINE),
            );

            let top_rect = Rect::from_min_max(
                Pos2::new(rect.left() + 28.0, rect.top() + 14.0),
                Pos2::new(rect.right() - 28.0, if is_launcher { rect.bottom() - 36.0 } else { rect.bottom() - 8.0 }),
            );
            ui.allocate_new_ui(egui::UiBuilder::new().max_rect(top_rect), |ui| {
                ui.horizontal(|ui| {
                    ui.label(display_title(title, 27.0));
                    if is_launcher {
                        ui.add_space(6.0);
                        let ver = match &self.installed {
                            Some((_, v)) if v != VERSION => format!("v{v} (instalador v{VERSION})"),
                            _ => format!("v{VERSION}"),
                        };
                        ui.label(RichText::new(ver).size(12.5).color(SUBTLE));
                    }
                });

                if is_launcher {
                    ui.add_space(2.0);
                    ui.horizontal(|ui| {
                        ui.spacing_mut().item_spacing.x = 6.0;
                        if self.game_is_109() || self.patch_check == Some(Eboot::Ok109) {
                            checked_badge(ui, "Bloodborne 1.09");
                        }
                        if let Some((dlcs, _)) = &self.dlc_found {
                            if !dlcs.is_empty() {
                                let label = if dlcs.iter().any(|d| d.title.contains("Old Hunters") || d.label.contains("03")) {
                                    "The Old Hunters"
                                } else {
                                    "DLC activo"
                                };
                                checked_badge(ui, label);
                            }
                        }
                    });
                } else {
                    ui.add(egui::Label::new(RichText::new(sub).size(13.5).color(MUTED)).truncate());
                }
            });

            if is_launcher {
                let tabs_rect = Rect::from_min_max(
                    Pos2::new(rect.left() + 28.0, rect.bottom() - 32.0),
                    Pos2::new(rect.right() - 28.0, rect.bottom() - 1.0),
                );
                ui.allocate_new_ui(egui::UiBuilder::new().max_rect(tabs_rect), |ui| {
                    ui.horizontal(|ui| {
                        ui.spacing_mut().item_spacing.x = 8.0;
                        if pad_connected {
                            ui.label(RichText::new("‹ LB").family(semi()).size(11.5).color(ACCENT));
                        }
                        for t in Tab::ALL {
                            let active = self.tab == t;
                            let fg = if active { INK } else { MUTED };
                            let btn = egui::Button::new(
                                RichText::new(t.label())
                                    .family(if active { semi() } else { egui::FontFamily::Proportional })
                                    .size(13.5)
                                    .color(fg),
                            )
                            .fill(Color32::TRANSPARENT)
                            .stroke(Stroke::NONE)
                            .min_size(Vec2::new(110.0, 30.0));
                            let r = ui.add(btn).on_hover_cursor(egui::CursorIcon::PointingHand);
                            if active {
                                ui.painter().line_segment(
                                    [Pos2::new(r.rect.left() + 4.0, rect.bottom() - 1.0), Pos2::new(r.rect.right() - 4.0, rect.bottom() - 1.0)],
                                    stroke(2.0, ACCENT),
                                );
                            }
                            if r.clicked() && !active {
                                self.tab = t;
                                self.pad_row = 0;
                                self.confirm_restore = None;
                            }
                        }
                        if pad_connected {
                            ui.label(RichText::new("RB ›").family(semi()).size(11.5).color(ACCENT));
                        }
                    });
                });
            }
        }

        fn handle_launcher_gamepad(&mut self, ctx: &egui::Context, down: u16) {
            if down == 0 || self.confirm_restore.is_some() {
                return;
            }
            if down & (XINPUT_LB | XINPUT_RB) != 0 {
                self.tab = self.tab.toggle();
                self.pad_row = 0;
                return;
            }
            if down & XINPUT_START != 0 {
                if play(Path::new(&self.target)).is_ok() {
                    ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                }
                return;
            }
            let has_multi_mon = self.monitors.max(self.settings.monitor) > 1;
            let row_count = match self.tab {
                Tab::Settings => if has_multi_mon { 11 } else { 10 },
                Tab::Files => 1,
            };
            if down & XINPUT_UP != 0 {
                self.pad_row = (self.pad_row + row_count - 1) % row_count;
            } else if down & XINPUT_DOWN != 0 {
                self.pad_row = (self.pad_row + 1) % row_count;
            } else if down & (XINPUT_LEFT | XINPUT_RIGHT | XINPUT_A) != 0 {
                let dir: i32 = if down & XINPUT_LEFT != 0 { -1 } else { 1 };
                self.step_focused_setting(dir);
            }
        }

        fn step_focused_setting(&mut self, dir: i32) {
            let cycle = |cur: i32, vals: &[i32]| -> i32 {
                let idx = vals.iter().position(|&x| x == cur).unwrap_or(0) as i32;
                vals[(idx + dir).rem_euclid(vals.len() as i32) as usize]
            };
            match (self.tab, self.pad_row) {
                (Tab::Settings, 0) => self.settings.resolution = cycle(self.settings.resolution, &[1080, 1440, 2160]),
                (Tab::Settings, 1) => self.settings.fps = cycle(self.settings.fps, &[30, 60]),
                (Tab::Settings, 3) => self.settings.window = cycle(self.settings.window, &[0, 1]),
                (Tab::Settings, 2) => self.settings.scaling = cycle(self.settings.scaling, &[0, 1]),
                (Tab::Settings, 5) => {
                    let next = match self.settings.preset() {
                        VisualPreset::Original => VisualPreset::Enhanced,
                        _ => VisualPreset::Original,
                    };
                    self.settings.apply_preset(next);
                }
                (Tab::Settings, 7) => self.settings.detail = cycle(self.settings.detail, &[1, 4, 8]),
                (Tab::Settings, 4) => self.settings.anisotropy = cycle(self.settings.anisotropy, &[0, 8, 16]),
                (Tab::Settings, 9) => self.settings.motion_blur = !self.settings.motion_blur,
                (Tab::Settings, 6) => self.settings.aberration = !self.settings.aberration,
                (Tab::Settings, 8) => {
                    self.settings.buttons = match (self.settings.buttons, dir >= 0) {
                        (Buttons::Auto, true) => Buttons::Xbox,
                        (Buttons::Xbox, true) => Buttons::Ps4,
                        (Buttons::Ps4, true) => Buttons::Auto,
                        (Buttons::Auto, false) => Buttons::Ps4,
                        (Buttons::Xbox, false) => Buttons::Auto,
                        (Buttons::Ps4, false) => Buttons::Xbox,
                    };
                }
                (Tab::Settings, 10) => {
                    let total = self.monitors.max(self.settings.monitor);
                    let list: Vec<i32> = (1..=total).collect();
                    self.settings.monitor = cycle(self.settings.monitor, &list);
                }
                (Tab::Files, _) => {
                    match backup::create_backup(Path::new(&self.target)) {
                        Ok(b) => {
                            self.backups = backup::list_backups(Path::new(&self.target));
                            self.toast = Some(Toast { text: format!("✔ Copia guardada: {}", b.label), color: OK });
                        }
                        Err(e) => self.toast = Some(Toast { text: e, color: WARN }),
                    }
                    return;
                }
                _ => return,
            }
            self.save_settings();
        }

        fn launcher_banners(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
            let local_diff = self.installed.as_ref().and_then(|(_, inst_ver)| {
                if update::newer(VERSION, inst_ver) {
                    Some((format!("Este instalador trae la versión {VERSION} (tienes la {inst_ver})."), "Actualizar ahora"))
                } else if !update::shaders_current(Path::new(&self.target)) {
                    Some(("Faltan shaders compilados o cambiaron en esta versión.".into(), "Preparar shaders"))
                } else {
                    None
                }
            });
            let remote_new = self.remote_update.lock().unwrap().clone();

            if let Some((msg, btn_label)) = local_diff {
                let dir = PathBuf::from(&self.target);
                egui::Frame::none()
                    .fill(ACCENT_BG)
                    .stroke(stroke(1.0, LINE_GOLD))
                    .rounding(Rounding::same(8.0))
                    .inner_margin(egui::Margin::symmetric(14.0, 8.0))
                    .show(ui, |ui| {
                        ui.set_width(ui.available_width());
                        right_row(ui, 32.0, |ui| {
                            if secondary(ui, btn_label, 136.0) {
                                self.start_update(Job::Apply { dir, reopen: false }, ctx);
                            }
                            let rem = ui.available_width().max(80.0);
                            ui.allocate_ui_with_layout(Vec2::new(rem, 24.0), egui::Layout::left_to_right(egui::Align::Center), |ui| {
                                ui.add(egui::Label::new(RichText::new(msg).family(semi()).size(13.0).color(INK)).truncate());
                            });
                        });
                    });
                ui.add_space(8.0);
            } else if let Some(new_ver) = remote_new {
                let dir = PathBuf::from(&self.target);
                egui::Frame::none()
                    .fill(ACCENT_BG)
                    .stroke(stroke(1.0, LINE_GOLD))
                    .rounding(Rounding::same(8.0))
                    .inner_margin(egui::Margin::symmetric(14.0, 8.0))
                    .show(ui, |ui| {
                        ui.set_width(ui.available_width());
                        right_row(ui, 32.0, |ui| {
                            if secondary(ui, "Actualizar", 146.0) {
                                self.start_update(Job::Fetch(dir, Some(new_ver.clone())), ctx);
                            }
                            let rem = ui.available_width().max(80.0);
                            ui.allocate_ui_with_layout(Vec2::new(rem, 24.0), egui::Layout::left_to_right(egui::Align::Center), |ui| {
                                ui.add(
                                    egui::Label::new(
                                        RichText::new(format!("Versión {new_ver} disponible · Tus partidas y ajustes no se tocan."))
                                            .family(semi())
                                            .size(13.0)
                                            .color(ACCENT),
                                    )
                                    .truncate(),
                                );
                            });
                        });
                    });
                ui.add_space(8.0);
            }

            if let Some(t) = &self.toast {
                let mut clear = false;
                egui::Frame::none()
                    .fill(SURFACE)
                    .stroke(stroke(1.0, t.color.linear_multiply(0.55)))
                    .rounding(Rounding::same(8.0))
                    .inner_margin(egui::Margin::symmetric(14.0, 8.0))
                    .show(ui, |ui| {
                        ui.set_width(ui.available_width());
                        right_row(ui, 32.0, |ui| {
                            if ghost_button(ui, "Cerrar", MUTED) {
                                clear = true;
                            }
                            let rem = ui.available_width().max(80.0);
                            ui.allocate_ui_with_layout(Vec2::new(rem, 24.0), egui::Layout::left_to_right(egui::Align::Center), |ui| {
                                ui.add(egui::Label::new(RichText::new(&t.text).size(13.0).color(t.color)).truncate());
                            });
                        });
                    });
                if clear {
                    self.toast = None;
                }
                ui.add_space(8.0);
            }
        }

        fn launcher_settings_tab(&mut self, ui: &mut egui::Ui, pad_on: bool) {
            let mut changed = false;
            let preset = self.settings.preset();
            let preset_opts: &[(VisualPreset, &str)] = match preset {
                VisualPreset::Custom => &[
                    (VisualPreset::Original, "Original (PS4)"),
                    (VisualPreset::Enhanced, "Alta"),
                    (VisualPreset::Custom, "Personalizada"),
                ],
                _ => &[(VisualPreset::Original, "Original (PS4)"), (VisualPreset::Enhanced, "Alta")],
            };
            let aniso_cur = match self.settings.anisotropy {
                8 => 8,
                16 => 16,
                _ => 0,
            };
            let total_monitors = self.monitors.max(self.settings.monitor);

            ui.add_space(2.0);
            ui.columns(2, |cols| {
                // Espacios justos: en la ventana de 880×660 caben todos los ajustes sin barra, también con un aviso encima (#130).
                // Columna izquierda
                let left = &mut cols[0];
                if let Some(v) = option_group(
                    left,
                    "Resolución",
                    self.settings.resolution,
                    &[(1080, "1920×1080"), (1440, "2560×1440"), (2160, "3840×2160")],
                    pad_on && self.pad_row == 0,
                ) {
                    self.settings.resolution = v;
                    changed = true;
                }
                left.add_space(6.0);

                if let Some(v) = option_group(
                    left,
                    "Modo de pantalla",
                    self.settings.window,
                    &[(0, "Sin bordes"), (1, "Ventana")],
                    pad_on && self.pad_row == 3,
                ) {
                    self.settings.window = v;
                    changed = true;
                }
                left.add_space(6.0);

                if let Some(p) = option_group(left, "Calidad", preset, preset_opts, pad_on && self.pad_row == 5) {
                    if p != VisualPreset::Custom {
                        self.settings.apply_preset(p);
                        changed = true;
                    }
                }
                left.add_space(6.0);

                if let Some(v) = option_group(
                    left,
                    "Detalle a distancia",
                    if self.settings.detail == 2 { 4 } else { self.settings.detail },
                    &[(1, "Original"), (4, "Alto"), (8, "Máximo")],
                    pad_on && self.pad_row == 7,
                ) {
                    self.settings.detail = v;
                    changed = true;
                }
                left.add_space(6.0);

                if let Some(v) = option_group(
                    left,
                    "Desenfoque de movimiento",
                    self.settings.motion_blur,
                    &[(true, "Activado"), (false, "Desactivado")],
                    pad_on && self.pad_row == 9,
                ) {
                    self.settings.motion_blur = v;
                    changed = true;
                }

                // Columna derecha
                let right = &mut cols[1];
                right.horizontal(|ui| {
                    ui.vertical(|ui| {
                        if let Some(v) = option_group(
                            ui,
                            "FPS",
                            self.settings.fps,
                            &[(30, "30 FPS"), (60, "60 FPS")],
                            pad_on && self.pad_row == 1,
                        ) {
                            self.settings.fps = v;
                            changed = true;
                        }
                    });
                    ui.add_space(16.0);
                    ui.vertical(|ui| {
                        if let Some(v) = option_group(
                            ui,
                            "Escalado",
                            self.settings.scaling,
                            &[(0, "Estándar"), (1, "Nítido")],
                            pad_on && self.pad_row == 2,
                        ) {
                            self.settings.scaling = v;
                            changed = true;
                        }
                    });
                });
                right.add_space(6.0);

                if let Some(v) = option_group(
                    right,
                    "Filtro anisotrópico",
                    aniso_cur,
                    &[(0, "4x"), (8, "8x"), (16, "16x")],
                    pad_on && self.pad_row == 4,
                ) {
                    self.settings.anisotropy = v;
                    changed = true;
                }
                right.add_space(6.0);

                if let Some(v) = option_group(
                    right,
                    "Aberración cromática",
                    self.settings.aberration,
                    &[(true, "Activada"), (false, "Desactivada")],
                    pad_on && self.pad_row == 6,
                ) {
                    self.settings.aberration = v;
                    changed = true;
                }
                right.add_space(6.0);

                if let Some(v) = option_group(
                    right,
                    "Iconos del mando",
                    self.settings.buttons,
                    &[(Buttons::Auto, "Automático"), (Buttons::Xbox, "Xbox"), (Buttons::Ps4, "PlayStation")],
                    pad_on && self.pad_row == 8,
                ) {
                    self.settings.buttons = v;
                    changed = true;
                }

                if total_monitors > 1 {
                    right.add_space(6.0);
                    let labels: Vec<(i32, String)> = (1..=total_monitors)
                        .map(|i| (i, if i == 1 { "Monitor 1".into() } else { format!("Monitor {i}") }))
                        .collect();
                    let refs: Vec<(i32, &str)> = labels.iter().map(|(i, s)| (*i, s.as_str())).collect();
                    if let Some(v) = option_group(right, "Monitor", self.settings.monitor, &refs, pad_on && self.pad_row == 10) {
                        self.settings.monitor = v;
                        changed = true;
                    }
                }
            });

            ui.add_space(6.0);
            let y = ui.cursor().top();
            let r = ui.max_rect();
            ui.painter().line_segment([Pos2::new(r.left(), y), Pos2::new(r.right(), y)], stroke(1.0, LINE));
            ui.add_space(6.0);

            ui.horizontal_wrapped(|ui| {
                ui.spacing_mut().item_spacing.x = 22.0;
                if ui.checkbox(&mut self.settings.background_sound, "Sonido en segundo plano").changed() {
                    changed = true;
                }
                if ui.checkbox(&mut self.settings.skip_logos, "Saltar los logos del inicio").changed() {
                    changed = true;
                }
                if ui.checkbox(&mut self.settings.updates, "Buscar actualizaciones al iniciar").changed() {
                    changed = true;
                }
            });

            if changed {
                self.save_settings();
            }
        }

        fn launcher_files_tab(&mut self, ui: &mut egui::Ui, ctx: &egui::Context, pad_on: bool) {
            let dir = PathBuf::from(&self.target);

            // 1. Partidas guardadas y respaldos (botones reservados primero a la derecha para truncado limpio)
            let (save_files, save_bytes) = backup::save_stats(&dir);
            egui::Frame::none()
                .fill(SURFACE)
                .stroke(stroke(1.0, if pad_on { ACCENT } else { LINE }))
                .rounding(Rounding::same(8.0))
                .inner_margin(egui::Margin::symmetric(16.0, 12.0))
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    right_row(ui, 32.0, |ui| {
                        if ghost_button(ui, "Abrir carpeta", INK) {
                            let user_dir = dir.join("user");
                            open_in_shell(if user_dir.exists() { &user_dir } else { &dir });
                        }
                        if !self.backups.is_empty() && ghost_button(ui, "Restaurar…", ACCENT) {
                            self.confirm_restore = self.backups.first().cloned();
                        }
                        if secondary(ui, "Respaldar ahora", 128.0) {
                            match backup::create_backup(&dir) {
                                Ok(b) => {
                                    self.backups = backup::list_backups(&dir);
                                    self.toast = Some(Toast { text: format!("✔ Copia guardada: {}", b.label), color: OK });
                                }
                                Err(e) => self.toast = Some(Toast { text: e, color: WARN }),
                            }
                        }

                        let rem = ui.available_width().max(80.0);
                        ui.allocate_ui_with_layout(Vec2::new(rem, 38.0), egui::Layout::top_down(egui::Align::LEFT), |ui| {
                            ui.set_max_width(rem);
                            ui.add(egui::Label::new(strong("Partidas guardadas", 14.5)).truncate());
                            let summary = if save_files > 0 {
                                format!(
                                    "Partida activa ({:.1} MB)  ·  {} {}",
                                    save_bytes as f64 / (1024.0 * 1024.0),
                                    self.backups.len(),
                                    if self.backups.len() == 1 { "copia en backups\\" } else { "copias en backups\\" }
                                )
                            } else {
                                format!("Sin partidas en user\\  ·  {} copias en backups\\", self.backups.len())
                            };
                            ui.add(egui::Label::new(RichText::new(summary).size(12.5).color(MUTED)).truncate());
                        });
                    });

                    if let Some(chosen) = self.confirm_restore.clone() {
                        ui.add_space(10.0);
                        egui::Frame::none()
                            .fill(BG)
                            .stroke(stroke(1.0, WARN.linear_multiply(0.6)))
                            .rounding(Rounding::same(6.0))
                            .inner_margin(egui::Margin::symmetric(12.0, 8.0))
                            .show(ui, |ui| {
                                ui.set_width(ui.available_width());
                                right_row(ui, 32.0, |ui| {
                                    if ghost_button(ui, "Cancelar", MUTED) {
                                        self.confirm_restore = None;
                                    }
                                    if secondary(ui, "Confirmar restauración", 158.0) {
                                        match backup::restore_backup(&dir, &chosen.path) {
                                            Ok(()) => {
                                                self.toast = Some(Toast { text: format!("✔ Partida restaurada desde {}", chosen.label), color: OK });
                                                self.confirm_restore = None;
                                            }
                                            Err(e) => self.toast = Some(Toast { text: e, color: BAD }),
                                        }
                                    }
                                    let rem = ui.available_width().max(80.0);
                                    ui.allocate_ui_with_layout(Vec2::new(rem, 28.0), egui::Layout::left_to_right(egui::Align::Center), |ui| {
                                        ui.label(RichText::new("Copia:").family(semi()).size(12.5).color(WARN));
                                        egui::ComboBox::from_id_salt("restore_pick")
                                            .selected_text(&chosen.label)
                                            .width((rem - 64.0).clamp(110.0, 240.0))
                                            .show_ui(ui, |ui| {
                                                for b in &self.backups {
                                                    if ui.selectable_label(b.name == chosen.name, &b.label).clicked() {
                                                        self.confirm_restore = Some(b.clone());
                                                    }
                                                }
                                            });
                                    });
                                });
                            });
                    }
                });

            ui.add_space(8.0);

            // 2. Rutas de juego y DLC (botones reservados primero a la derecha para que ninguna ruta larga los pise)
            egui::Frame::none()
                .fill(SURFACE)
                .stroke(stroke(1.0, LINE))
                .rounding(Rounding::same(8.0))
                .inner_margin(egui::Margin::symmetric(16.0, 12.0))
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    ui.label(strong("Juego y DLC", 14.5));
                    ui.add_space(6.0);

                    // Fila Juego
                    right_row(ui, 36.0, |ui| {
                        if ghost_button(ui, "Reubicar…", INK) {
                            if let Some(p) = pick_folder(&self.game) {
                                self.set(Slot::Game, p);
                                if self.game_is_109() || self.patch_check == Some(Eboot::Ok109) {
                                    self.persist_routes("✔ Ruta del juego actualizada.");
                                } else {
                                    self.toast = Some(Toast { text: "Esa carpeta necesita además la actualización 1.09.".into(), color: WARN });
                                }
                            }
                        }
                        let rem = (ui.available_width() - 8.0).max(80.0);
                        ui.allocate_ui_with_layout(Vec2::new(rem, 36.0), egui::Layout::top_down(egui::Align::LEFT), |ui| {
                            ui.set_max_width(rem);
                            let st = self.game_status();
                            let (mark, col, status_txt) = match &st {
                                Some(s) if s.color == OK => ("✔", OK, s.text.as_str()),
                                Some(s) => ("!", s.color, s.text.as_str()),
                                None => ("○", MUTED, "Sin configurar"),
                            };
                            ui.horizontal(|ui| {
                                ui.set_max_width(rem);
                                ui.label(RichText::new(mark).color(col).size(13.0));
                                ui.label(RichText::new("Juego:").family(semi()).size(13.0).color(INK));
                                ui.add(egui::Label::new(RichText::new(status_txt).size(12.5).color(col)).truncate());
                            });
                            if !self.game.is_empty() {
                                ui.add(egui::Label::new(RichText::new(&self.game).size(12.0).color(SUBTLE)).truncate());
                            }
                        });
                    });

                    if !self.game_is_109() {
                        ui.add_space(6.0);
                        right_row(ui, 36.0, |ui| {
                            if ghost_button(ui, "Elegir 1.09…", ACCENT) {
                                if let Some(p) = pick_folder(&self.patch) {
                                    self.set(Slot::Patch, p);
                                    self.persist_routes("✔ Actualización 1.09 guardada.");
                                }
                            }
                            let rem = (ui.available_width() - 8.0).max(80.0);
                            ui.allocate_ui_with_layout(Vec2::new(rem, 36.0), egui::Layout::top_down(egui::Align::LEFT), |ui| {
                                ui.set_max_width(rem);
                                let ok = self.patch_check == Some(Eboot::Ok109);
                                ui.horizontal(|ui| {
                                    ui.set_max_width(rem);
                                    ui.label(RichText::new(if ok { "✔" } else { "!" }).color(if ok { OK } else { WARN }).size(13.0));
                                    ui.label(RichText::new("Actualización 1.09:").family(semi()).size(13.0).color(INK));
                                    ui.add(
                                        egui::Label::new(
                                            RichText::new(if ok { "Verificada" } else { "Falta elegir carpeta 1.09" })
                                                .size(12.5)
                                                .color(if ok { OK } else { WARN }),
                                        )
                                        .truncate(),
                                    );
                                });
                                if !self.patch.is_empty() {
                                    ui.add(egui::Label::new(RichText::new(&self.patch).size(12.0).color(SUBTLE)).truncate());
                                }
                            });
                        });
                    }

                    ui.add_space(6.0);
                    // Fila DLC: nombres detectados en una línea, ruta truncada debajo, botones fijos a la derecha
                    right_row(ui, 36.0, |ui| {
                        if !self.dlc.is_empty() && ghost_button(ui, "Quitar", MUTED) {
                            self.dlc.clear();
                            self.dlc_found = None;
                            self.persist_routes("✔ DLC desactivados.");
                        }
                        if ghost_button(ui, if self.dlc.is_empty() { "Añadir DLC…" } else { "Cambiar…" }, ACCENT) {
                            if let Some(p) = pick_folder(&self.dlc) {
                                self.set(Slot::Dlc, p);
                                self.persist_routes("✔ Carpeta de DLC actualizada.");
                            }
                        }

                        let rem = (ui.available_width() - 8.0).max(80.0);
                        let dlc_st = self.dlc_status();
                        let has_dlc = dlc_st.as_ref().is_some_and(|s| s.color == OK);
                        let row_h = if self.dlc.is_empty() { 22.0 } else { 36.0 };
                        ui.allocate_ui_with_layout(Vec2::new(rem, row_h), egui::Layout::top_down(egui::Align::LEFT), |ui| {
                            ui.set_max_width(rem);
                            ui.horizontal(|ui| {
                                ui.set_max_width(rem);
                                ui.label(RichText::new(if has_dlc { "✔" } else { "○" }).color(if has_dlc { OK } else { SUBTLE }).size(13.0));
                                ui.label(RichText::new("DLC:").family(semi()).size(13.0).color(INK));
                                let names = match &dlc_st {
                                    Some(s) => s.text.as_str(),
                                    None => "ninguno. Arrastra aquí los .pkg o su carpeta.",
                                };
                                let col = dlc_st.as_ref().map(|s| s.color).unwrap_or(MUTED);
                                ui.add(egui::Label::new(RichText::new(names).size(12.5).color(col)).truncate());
                            });
                            if !self.dlc.is_empty() {
                                ui.add(egui::Label::new(RichText::new(&self.dlc).size(12.0).color(SUBTLE)).truncate());
                            }
                        });
                    });
                });

            ui.add_space(8.0);

            // 3. Mantenimiento y diagnóstico
            egui::Frame::none()
                .fill(SURFACE)
                .stroke(stroke(1.0, LINE))
                .rounding(Rounding::same(8.0))
                .inner_margin(egui::Margin::symmetric(16.0, 12.0))
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    right_row(ui, 32.0, |ui| {
                        if ghost_button(ui, "Desinstalar…", BAD) {
                            self.uninstall = Some(Uninstall::new(dir.clone()));
                        }
                        if ghost_button(ui, "Instalar de cero…", MUTED) {
                            self.page = Page::Setup;
                        }
                        if ghost_button(ui, "Reparar", INK) {
                            self.start_update(Job::Apply { dir: dir.clone(), reopen: false }, ctx);
                        }
                        let run_log = dir.join("out").join("run.log");
                        if run_log.exists() && ghost_button(ui, "Ver run.log", INK) {
                            open_in_shell(&run_log);
                        }
                        if ghost_button(ui, "Carpeta", INK) {
                            open_in_shell(&dir);
                        }

                        let rem = (ui.available_width() - 8.0).max(80.0);
                        ui.allocate_ui_with_layout(Vec2::new(rem, 36.0), egui::Layout::top_down(egui::Align::LEFT), |ui| {
                            ui.set_max_width(rem);
                            ui.add(egui::Label::new(strong("Instalación", 14.0)).truncate());
                            ui.add(egui::Label::new(RichText::new(dir.display().to_string()).size(12.0).color(SUBTLE)).truncate());
                        });
                    });
                });
        }

        fn launcher_page(&mut self, ui: &mut egui::Ui, ctx: &egui::Context, pad_on: bool) {
            self.launcher_banners(ui, ctx);
            egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| {
                match self.tab {
                    Tab::Settings => self.launcher_settings_tab(ui, pad_on),
                    Tab::Files => self.launcher_files_tab(ui, ctx, pad_on),
                }
            });
        }

        fn launcher_footer(&mut self, ui: &mut egui::Ui, ctx: &egui::Context, pad_on: bool) {
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let enter = ctx.memory(|m| m.focused().is_none())
                    && ctx.input(|i| i.key_pressed(egui::Key::Enter))
                    && self.confirm_restore.is_none();
                if primary(ui, true, "Jugar Bloodborne", 184.0) || enter {
                    match play(Path::new(&self.target)) {
                        Ok(()) => ctx.send_viewport_cmd(egui::ViewportCommand::Close),
                        Err(e) => self.toast = Some(Toast { text: e, color: BAD }),
                    }
                }
                if secondary(ui, "Cerrar", 104.0) {
                    ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                }

                let hint = if pad_on {
                    "Mando activo  ·  LB/RB: pestaña  ·  ↑↓←→: cambiar ajuste  ·  Start: jugar"
                } else {
                    "En partida: F1 o Back + Start abre Opciones"
                };
                let rem = ui.available_width().max(80.0);
                ui.allocate_ui_with_layout(Vec2::new(rem, 24.0), egui::Layout::left_to_right(egui::Align::Center), |ui| {
                    ui.add(egui::Label::new(RichText::new(hint).size(12.5).color(MUTED)).truncate());
                });
            });
        }

        fn game_status(&self) -> Option<Status> {
            let g = self.game_check.as_ref()?;
            Some(if !g.ok() {
                Status { text: format!("No es la carpeta del juego: falta {}", g.missing.join(", ")), color: BAD }
            } else {
                match &g.eboot {
                    Eboot::Ok109 => Status { text: "Bloodborne 1.09".into(), color: OK },
                    Eboot::OtherVersion(_) => Status { text: "Versión anterior: añade la actualización 1.09".into(), color: WARN },
                    e => Status { text: e.explain(), color: BAD },
                }
            })
        }

        fn patch_status(&self) -> Option<Status> {
            if self.game_is_109() {
                return Some(Status { text: "No hace falta: tu juego ya es la 1.09".into(), color: SUBTLE });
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
                Status {
                    text: if other.is_empty() {
                        "No hay ningún .pkg en esa carpeta".into()
                    } else {
                        format!("Ninguno pertenece a Bloodborne ({})", other.join(", "))
                    },
                    color: BAD,
                }
            } else {
                let names: Vec<String> = ok
                    .iter()
                    .map(|d| {
                        let clean = d.title.trim().trim_start_matches("Bloodborne").trim_start_matches([':', '-', ' ']).trim();
                        if clean.is_empty() { d.label.clone() } else { clean.to_string() }
                    })
                    .collect();
                Status { text: names.join(" · "), color: OK }
            })
        }

        fn source_row(ui: &mut egui::Ui, title: &str, hint: &str, path: &str, status: Option<Status>, enabled: bool) -> Option<String> {
            let mut picked = None;
            let filled = status.as_ref().is_some_and(|s| s.color == OK);
            let border = if filled { OK.linear_multiply(0.4) } else { LINE };
            egui::Frame::none()
                .fill(SURFACE)
                .stroke(stroke(1.0, border))
                .rounding(Rounding::same(8.0))
                .inner_margin(egui::Margin::symmetric(14.0, 9.0))
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    right_row(ui, 36.0, |ui| {
                        if enabled && secondary(ui, if path.is_empty() { "Buscar…" } else { "Cambiar…" }, 88.0) {
                            picked = pick_folder(path);
                        }
                        let rem = (ui.available_width() - 6.0).max(80.0);
                        ui.allocate_ui_with_layout(Vec2::new(rem, 42.0), egui::Layout::left_to_right(egui::Align::Center), |ui| {
                            ui.set_max_width(rem);
                            let mark = match &status {
                                Some(s) if s.color == OK => ("✔", OK),
                                Some(s) if s.color == BAD => ("✖", BAD),
                                Some(s) if s.color == WARN => ("!", WARN),
                                _ => ("○", SUBTLE),
                            };
                            ui.add_sized([18.0, 20.0], egui::Label::new(RichText::new(mark.0).size(14.5).color(mark.1)));
                            let text_w = (rem - 26.0).max(60.0);
                            ui.vertical(|ui| {
                                ui.set_max_width(text_w);
                                ui.add(egui::Label::new(strong(title, 14.0).color(if enabled { INK } else { SUBTLE })).truncate());
                                if !path.is_empty() && enabled {
                                    ui.add(egui::Label::new(RichText::new(path).size(12.0).color(SUBTLE)).truncate());
                                }
                                match &status {
                                    Some(s) => {
                                        ui.add(egui::Label::new(RichText::new(&s.text).size(12.5).color(s.color)).truncate());
                                    }
                                    None => {
                                        ui.add(egui::Label::new(RichText::new(hint).size(12.5).color(MUTED)).truncate());
                                    }
                                }
                            });
                        });
                    });
                });
            picked
        }

        fn setup_page(&mut self, ui: &mut egui::Ui) {
            egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| {
                self.setup_page_inner(ui);
            });
        }

        fn setup_page_inner(&mut self, ui: &mut egui::Ui) {
            right_row(ui, 30.0, |ui| {
                if let Some((dir, _)) = self.installed.clone() {
                    if ghost_button(ui, "Volver al lanzador", ACCENT) {
                        self.load_installed_context(&dir);
                        self.page = Page::Launcher;
                    }
                }
                let rem = ui.available_width().max(80.0);
                ui.allocate_ui_with_layout(Vec2::new(rem, 22.0), egui::Layout::left_to_right(egui::Align::Center), |ui| {
                    ui.add(egui::Label::new(RichText::new("Elige tus carpetas o arrástralas a esta ventana.").size(13.0).color(MUTED)).truncate());
                });
            });
            ui.add_space(6.0);

            let rows: [(Slot, &str, &str); 3] = [
                (Slot::Game, "1. Juego (CUSA00900)", "Carpeta volcada y descifrada de tu PS4"),
                (Slot::Patch, "2. Actualización 1.09", "Solo si tu juego no es ya la 1.09"),
                (Slot::Dlc, "3. DLC (opcional)", "Carpeta con los .pkg de The Old Hunters"),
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
                ui.label(RichText::new(n).size(12.5).color(BAD));
            }

            ui.add_space(6.0);
            ui.columns(2, |cols| {
                if let Some(res) = option_group(
                    &mut cols[0],
                    "Resolución",
                    self.settings.resolution,
                    &[(1080, "1920×1080"), (1440, "2560×1440"), (2160, "3840×2160")],
                    false,
                ) {
                    self.settings.resolution = res;
                }
                if let Some(fps) = option_group(
                    &mut cols[1],
                    "FPS",
                    self.settings.fps,
                    &[(30, "30 FPS"), (60, "60 FPS")],
                    false,
                ) {
                    self.settings.fps = fps;
                }
            });

            ui.add_space(10.0);
            ui.horizontal_wrapped(|ui| {
                ui.label(strong("Instalar en:", 13.5));
                ui.label(RichText::new("(unos 2 GB; el juego original no se copia)").size(12.0).color(SUBTLE));
            });
            ui.allocate_ui_with_layout(egui::vec2(ui.available_width(), 32.0), egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if secondary(ui, "Cambiar…", 88.0) {
                    if let Some(p) = pick_folder(&self.target) {
                        self.target = own_folder(&p);
                        diag::log(&format!("destino elegido: {:?}", self.target));
                    }
                }
                ui.add(egui::TextEdit::singleline(&mut self.target).desired_width(ui.available_width()).margin(egui::vec2(8.0, 5.0)));
            });
            ui.add_space(2.0);
            ui.horizontal_wrapped(|ui| {
                ui.checkbox(&mut self.desktop, "Accesos directos en el Escritorio (Bloodborne y Moon Presence)");
            });
        }

        fn setup_footer(&mut self, ui: &mut egui::Ui) {
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if primary(ui, self.ready(), "Instalar", 150.0) {
                    self.start_install();
                }
                let game_usable = self.game_check.as_ref().is_some_and(|g| g.ok() && matches!(g.eboot, Eboot::Ok109 | Eboot::OtherVersion(_)));
                let hint = if self.game.is_empty() {
                    "Falta elegir la carpeta del juego (CUSA00900)"
                } else if !game_usable {
                    "Esa carpeta no sirve: revisa el aviso en rojo"
                } else if !self.game_is_109() && self.patch_check != Some(Eboot::Ok109) {
                    "Falta elegir la actualización 1.09"
                } else if self.target.trim().is_empty() {
                    "Falta la carpeta de destino"
                } else {
                    "Compila los shaders para tu gráfica (unos 2 minutos)"
                };
                let rem = ui.available_width().max(80.0);
                ui.allocate_ui_with_layout(Vec2::new(rem, 24.0), egui::Layout::left_to_right(egui::Align::Center), |ui| {
                    ui.add(egui::Label::new(RichText::new(hint).size(12.5).color(MUTED)).truncate());
                });
            });
        }

        fn poster_texture(&mut self, ctx: &egui::Context) -> Option<egui::TextureHandle> {
            const W: usize = 1600;
            const H: usize = 900;
            let key = format!("{}|{}", self.game, self.patch);
            if self.poster_cache.as_ref().is_none_or(|(k, _)| k != &key) {
                let tex = (!self.game.is_empty())
                    .then(|| {
                        let patch = (!self.patch.is_empty()).then(|| Path::new(self.patch.as_str()));
                        let rgba = art::load_hero_backdrop(Path::new(&self.game), patch, W, H, 0.95)?;
                        let img = egui::ColorImage::from_rgba_unmultiplied([W, H], &rgba);
                        Some(ctx.load_texture("poster", img, egui::TextureOptions::LINEAR))
                    })
                    .flatten();
                self.poster_cache = Some((key, tex));
            }
            self.poster_cache.as_ref().and_then(|(_, t)| t.clone())
        }

        /// Las pantallas de un solo paso (instalando, listo, versión nueva, desinstalar): el arte del juego del jugador a ventana
        /// completa, con su logo, y debajo, centrado, un título, una frase y los botones. Todas empiezan a la misma altura, así que
        /// de «instalando» a «listo» solo cambia la barra por los botones (#130).
        fn poster(&mut self, ctx: &egui::Context, pad_down: u16) {
            let failed = self.progress.as_ref().is_some_and(|p| p.lock().unwrap().error.is_some());
            let height = if self.uninstall.is_some() {
                250.0
            } else if self.page == Page::Work && (failed || self.details) {
                345.0
            } else {
                206.0
            };
            let tex = self.poster_texture(ctx);
            egui::CentralPanel::default().frame(egui::Frame::none().fill(BG)).show(ctx, |ui| {
                let rect = ui.max_rect();
                let top = (rect.bottom() - height).max(rect.top() + 12.0);
                if let Some(tex) = tex {
                    let (have, want) = (16.0 / 9.0, rect.width() / rect.height().max(1.0));
                    let uv = if want >= have {
                        let v = have / want;
                        let v0 = (1.0 - v) * 0.3;
                        Rect::from_min_max(Pos2::new(0.0, v0), Pos2::new(1.0, v0 + v))
                    } else {
                        let u = want / have;
                        Rect::from_min_max(Pos2::new((1.0 - u) * 0.5, 0.0), Pos2::new((1.0 + u) * 0.5, 1.0))
                    };
                    ui.painter().image(tex.id(), rect, uv, Color32::WHITE);
                    let clear = Color32::from_rgba_unmultiplied(13, 13, 17, 0);
                    let dark = Color32::from_rgba_unmultiplied(13, 13, 17, 232);
                    let fade = Rect::from_min_max(Pos2::new(rect.left(), (top - 110.0).max(rect.top())), Pos2::new(rect.right(), top + 30.0));
                    paint_gradient_rect(ui.painter(), fade, clear, clear, dark, dark);
                    ui.painter().rect_filled(Rect::from_min_max(fade.left_bottom(), rect.max), Rounding::ZERO, dark);
                }
                let width = (rect.width() - 56.0).min(520.0);
                let column = Rect::from_min_max(
                    Pos2::new(rect.center().x - width * 0.5, top),
                    Pos2::new(rect.center().x + width * 0.5, rect.bottom() - 12.0),
                );
                let layout = egui::Layout::top_down(egui::Align::Center);
                ui.allocate_new_ui(egui::UiBuilder::new().max_rect(column).layout(layout), |ui| {
                    if self.uninstall.is_some() {
                        return self.poster_uninstall(ui, ctx);
                    }
                    match self.page {
                        Page::Done => self.poster_done(ui, ctx, pad_down),
                        Page::Offer => self.poster_offer(ui, ctx, pad_down),
                        _ => self.poster_work(ui, ctx),
                    }
                });
            });
        }

        fn poster_done(&mut self, ui: &mut egui::Ui, ctx: &egui::Context, pad_down: u16) {
            let text = match &self.updated {
                Some(Some(v)) => format!("Ya tienes la versión {v}. Tus partidas y ajustes no se tocan."),
                Some(None) => format!("Ya tenías la última versión ({VERSION})."),
                None if self.desktop => "También está en el escritorio y en Inicio, buscando «Bloodborne».".into(),
                None => "También está en Inicio, buscando «Bloodborne».".into(),
            };
            poster_text(ui, "Listo para jugar", &text);
            let enter = ctx.memory(|m| m.focused().is_none()) && ctx.input(|i| i.key_pressed(egui::Key::Enter));
            if primary(ui, true, "Jugar", POSTER_W) || enter || pad_down & (XINPUT_A | XINPUT_START) != 0 {
                match play(Path::new(&self.target)) {
                    Ok(()) => ctx.send_viewport_cmd(egui::ViewportCommand::Close),
                    Err(e) => self.toast = Some(Toast { text: e, color: BAD }),
                }
            }
            ui.add_space(4.0);
            if self.updated.is_some() {
                // Tras actualizar, esta ventana es aún la versión de antes: solo jugar o cerrar.
                if secondary(ui, "Cerrar", POSTER_W) {
                    ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                }
            } else {
            button_pair(ui, |ui, w| {
                if secondary(ui, "Configuración", w) {
                    self.tab = Tab::Settings;
                    self.page = Page::Launcher;
                    ctx.request_repaint();
                }
                if secondary(ui, "Cerrar", w) {
                    ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                }
            });
            }
            if let Some(t) = &self.toast {
                ui.add(egui::Label::new(RichText::new(&t.text).size(13.0).color(t.color)).wrap());
            }
        }

        fn poster_offer(&mut self, ui: &mut egui::Ui, ctx: &egui::Context, pad_down: u16) {
            let have = self.installed.as_ref().map_or(VERSION, |(_, v)| v.as_str());
            poster_text(ui, "Hay una versión nueva", &format!("{have}  →  {}. Tus partidas y ajustes no se tocan.", self.offer));
            let enter = ctx.memory(|m| m.focused().is_none()) && ctx.input(|i| i.key_pressed(egui::Key::Enter));
            if primary(ui, true, "Actualizar", POSTER_W) || enter || pad_down & (XINPUT_A | XINPUT_START) != 0 {
                self.start_update(Job::Fetch(own_dir(), Some(self.offer.clone())), ctx);
            }
            ui.add_space(4.0);
            if secondary(ui, "Jugar sin actualizar", POSTER_W) && play(&own_dir()).is_ok() {
                ctx.send_viewport_cmd(egui::ViewportCommand::Close);
            }
        }

        fn poster_work(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
            let p = self.progress.as_ref().unwrap().lock().unwrap().clone();
            let failed = p.error.is_some();
            let (title, text) = match (&self.job, failed) {
                (Job::Install, false) => ("Instalando", "Tarda unos minutos. Puedes dejar esta ventana en segundo plano."),
                (Job::Install, true) => ("No se pudo instalar", "Tu copia original del juego no se ha modificado."),
                (Job::Apply { reopen: false, .. }, false) => ("Actualizando", "Tus partidas y ajustes no se tocan."),
                (Job::Apply { reopen: true, .. }, false) => ("Actualizando", "El juego se abrirá al terminar. Tus partidas y ajustes no se tocan."),
                (_, false) => ("Actualizando", "Tus partidas y ajustes no se tocan."),
                (_, true) => ("No se pudo actualizar", "Tus partidas y la versión anterior siguen intactas."),
            };
            poster_text(ui, title, text);
            right_row(ui, 22.0, |ui| {
                ui.label(RichText::new(format!("{:.0} %", p.fraction * 100.0)).family(semi()).size(14.0).color(ACCENT));
                let rem = ui.available_width().max(80.0);
                ui.allocate_ui_with_layout(Vec2::new(rem, 20.0), egui::Layout::left_to_right(egui::Align::Center), |ui| {
                    ui.add(egui::Label::new(strong(&p.step, 13.5)).truncate());
                });
            });
            ui.add_space(3.0);
            let (rect, _) = ui.allocate_exact_size(egui::vec2(ui.available_width(), 8.0), egui::Sense::hover());
            ui.painter().rect_filled(rect, Rounding::same(4.0), SURFACE_HOVER);
            let mut bar = rect;
            bar.set_width(rect.width() * p.fraction.clamp(0.0, 1.0));
            ui.painter().rect_filled(bar, Rounding::same(4.0), if failed { BAD } else { ACCENT });
            ui.add_space(8.0);
            if let Some(e) = &p.error {
                ui.add(egui::Label::new(RichText::new(e).size(13.0).color(BAD)).wrap());
                ui.add_space(6.0);
                if let Some(dir) = self.job.updating().map(Path::to_path_buf) {
                    button_pair(ui, |ui, w| {
                        if primary(ui, true, "Reintentar", w) {
                            self.start_update(self.job.clone(), ctx);
                        }
                        if dir.join("bbnative.exe").exists() && secondary(ui, "Jugar sin actualizar", w) && play(&dir).is_ok() {
                            ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                        }
                    });
                } else if primary(ui, true, "Volver", POSTER_W) {
                    self.page = Page::Setup;
                    ctx.request_repaint();
                }
                ui.add_space(6.0);
            } else if ui
                .add(
                    egui::Label::new(RichText::new(if self.details { "Ocultar detalles" } else { "Ver detalles" }).size(12.5).color(MUTED))
                        .sense(egui::Sense::click()),
                )
                .on_hover_cursor(egui::CursorIcon::PointingHand)
                .clicked()
            {
                self.details = !self.details;
                ctx.request_repaint();
            }
            if failed || self.details {
                ui.add_space(4.0);
                let room = (ui.available_height() - 26.0).max(40.0);
                egui::Frame::none().fill(SURFACE).stroke(stroke(1.0, LINE)).rounding(Rounding::same(8.0)).inner_margin(egui::Margin::same(12.0)).show(
                    ui,
                    |ui| {
                        ui.set_width(ui.available_width());
                        ui.with_layout(egui::Layout::top_down(egui::Align::LEFT), |ui| {
                            egui::ScrollArea::vertical().max_height(room).auto_shrink([false, true]).stick_to_bottom(true).show(ui, |ui| {
                                for l in &p.log {
                                    ui.label(RichText::new(l).size(12.0).color(MUTED).monospace());
                                }
                            });
                        });
                    },
                );
            }
            if !p.done {
                ctx.request_repaint_after(std::time::Duration::from_millis(100));
            }
        }

        fn poster_uninstall(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
            let u = self.uninstall.as_mut().unwrap();
            let line = |ui: &mut egui::Ui, text: &str, color: Color32| {
                ui.add(egui::Label::new(RichText::new(text).size(13.0).color(color)).wrap());
            };
            if u.poll() {
                poster_text(ui, "Desinstalando", &format!("Borrando lo instalado en {}. Puede tardar un poco.", u.dir.display()));
                ui.add_space(6.0);
                ui.add(egui::Spinner::new().size(22.0).color(ACCENT));
                ctx.request_repaint_after(std::time::Duration::from_millis(100));
                return;
            }
            let mut back = false;
            match &u.result {
                None => {
                    poster_text(ui, "Desinstalar", &format!("Se borra lo instalado en {}. Tu copia original del juego no se toca.", u.dir.display()));
                    ui.checkbox(&mut u.keep, "Conservar mis partidas, respaldos y ajustes");
                    ui.add_space(2.0);
                    line(ui, if u.keep { " " } else { "Tus partidas y sus copias de seguridad se borrarán para siempre." }, WARN);
                    ui.add_space(6.0);
                    button_pair(ui, |ui, w| {
                        back = secondary(ui, "Cancelar", w);
                        if secondary(ui, "Desinstalar", w) {
                            u.start(ctx);
                            ctx.request_repaint();
                        }
                    });
                }
                Some(Ok(r)) => {
                    let text = if u.keep {
                        format!("Tus partidas y ajustes siguen en {}. Si vuelves a instalar ahí, los recuperas.", u.dir.display())
                    } else {
                        "Tu copia original del juego no se ha tocado.".into()
                    };
                    poster_text(ui, "Desinstalado", &text);
                    let other: Vec<&str> = r.left.iter().map(String::as_str).filter(|n| !(u.keep && uninstall::KEPT.contains(n))).collect();
                    if !other.is_empty() {
                        line(ui, &format!("En la carpeta queda lo que no creó el instalador: {}", other.join(", ")), MUTED);
                        ui.add_space(6.0);
                    }
                    if primary(ui, true, "Cerrar", POSTER_W) {
                        ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                    }
                }
                Some(Err(errors)) => {
                    poster_text(ui, "No se pudo desinstalar todo", "Cierra el juego si está abierto y vuelve a intentarlo.");
                    egui::ScrollArea::vertical().max_height(64.0).show(ui, |ui| {
                        for f in errors {
                            line(ui, f, BAD);
                        }
                    });
                    ui.add_space(6.0);
                    button_pair(ui, |ui, w| {
                        back = secondary(ui, "Cancelar", w);
                        if secondary(ui, "Reintentar", w) {
                            u.start(ctx);
                            ctx.request_repaint();
                        }
                    });
                }
            }
            if back {
                self.uninstall = None;
                if self.installed.is_none() {
                    ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                }
                ctx.request_repaint();
            }
        }

        /// Soltado en el lanzador, ya instalado: se comprueba y se guarda, como con los botones de «Archivos y partidas». Lo que no
        /// sirve no cambia nada de lo que había (#130).
        fn dropped_installed(&mut self, f: &Path) {
            self.tab = Tab::Files;
            let warn = |text: String| Some(Toast { text, color: WARN });
            match classify(f, true) {
                Some((Slot::Dlc, dir)) => {
                    if check::scan_dlc(&dir).0.is_empty() {
                        self.toast = warn("Esos .pkg no son DLC de Bloodborne (CUSA00900).".into());
                        return;
                    }
                    self.set(Slot::Dlc, dir.display().to_string());
                    self.persist_routes("✔ DLC añadidos. El juego los verá la próxima vez que lo abras.");
                }
                Some((Slot::Patch, _)) if self.game_is_109() => self.toast = warn("No hace falta: tu juego ya es la 1.09.".into()),
                Some((Slot::Patch, dir)) => {
                    if check::check_eboot(&dir.join("eboot.bin")) != Eboot::Ok109 {
                        self.toast = warn("Esa actualización no es la 1.09.".into());
                        return;
                    }
                    self.set(Slot::Patch, dir.display().to_string());
                    self.persist_routes("✔ Actualización 1.09 guardada.");
                }
                Some((Slot::Game, dir)) => {
                    let g = check::check_game(&dir);
                    if !g.ok() || !(g.eboot == Eboot::Ok109 || self.patch_check == Some(Eboot::Ok109)) {
                        self.toast = warn("Esa carpeta del juego no está completa o no es la 1.09.".into());
                        return;
                    }
                    self.set(Slot::Game, dir.display().to_string());
                    self.persist_routes("✔ Ruta del juego actualizada.");
                }
                None => self.toast = warn(format!("{}: no es el juego, su actualización 1.09 ni un DLC (.pkg)", f.display())),
            }
        }

        fn dropped(&mut self, ctx: &egui::Context) {
            let files: Vec<PathBuf> = ctx.input(|i| i.raw.dropped_files.iter().filter_map(|f| f.path.clone()).collect());
            if self.uninstall.is_some() {
                return;
            }
            if self.page == Page::Launcher {
                return files.iter().for_each(|f| self.dropped_installed(f));
            }
            if self.page != Page::Setup {
                return;
            }
            for f in files {
                diag::log(&format!("soltado {:?} en instalar: {:?}", f, classify(&f, !self.game.is_empty())));
                match classify(&f, !self.game.is_empty()) {
                    Some((slot, dir)) => self.set(slot, dir.display().to_string()),
                    None => self.notice = Some(format!("{}: no es una carpeta de Bloodborne, actualización 1.09 ni DLC (.pkg)", f.display())),
                }
            }
        }
    }

    impl eframe::App for App {
        fn update(&mut self, ctx: &egui::Context, _: &mut eframe::Frame) {
            diag::beat();
            let page = match (self.uninstall.is_some(), self.page) {
                (true, _) => "desinstalar",
                (_, Page::Setup) => "instalar",
                (_, Page::Work) => "trabajando",
                (_, Page::Done) => "listo",
                (_, Page::Launcher) => "lanzador",
                (_, Page::Offer) => "versión nueva",
            };
            if *diag::PAGE.lock().unwrap() != page {
                *diag::PAGE.lock().unwrap() = page;
                diag::log(&format!("pantalla: {page}"));
            }
            self.dropped(ctx);
            self.finish_work(ctx);

            let snap = *self.pad_state.lock().unwrap();
            let pad_down = snap.buttons & !self.prev_pad_buttons;
            self.prev_pad_buttons = snap.buttons;

            if self.page == Page::Launcher && self.uninstall.is_none() {
                self.handle_launcher_gamepad(ctx, pad_down);
                if ctx.input(|i| i.modifiers.ctrl && i.key_pressed(egui::Key::Tab)) {
                    self.tab = self.tab.toggle();
                    self.pad_row = 0;
                }
            }

            if self.uninstall.is_some() || matches!(self.page, Page::Work | Page::Done | Page::Offer) {
                return self.poster(ctx, pad_down);
            }

            let hero_frame = egui::Frame::none().fill(SURFACE).inner_margin(egui::Margin::ZERO);
            egui::TopBottomPanel::top("hero").frame(hero_frame).show(ctx, |ui| {
                self.draw_hero(ui, ctx, snap.connected);
            });

            let footer = egui::Frame::none()
                .fill(SURFACE)
                .inner_margin(egui::Margin::symmetric(28.0, 12.0))
                .stroke(stroke(1.0, LINE));
            egui::TopBottomPanel::bottom("footer").frame(footer).show(ctx, |ui| {
                if self.page == Page::Launcher {
                    self.launcher_footer(ui, ctx, snap.connected);
                } else {
                    self.setup_footer(ui);
                }
            });

            let body = egui::Frame::none()
                .fill(BG)
                .inner_margin(egui::Margin { left: 28.0, right: 28.0, top: 14.0, bottom: 10.0 });
            egui::CentralPanel::default().frame(body).show(ctx, |ui| {
                if self.page == Page::Launcher {
                    self.launcher_page(ui, ctx, snap.connected);
                } else {
                    self.setup_page(ui);
                }
            });

            if ctx.input(|i| !i.raw.hovered_files.is_empty()) {
                let screen = ctx.screen_rect();
                let painter = ctx.layer_painter(egui::LayerId::new(egui::Order::Foreground, egui::Id::new("drop")));
                painter.rect_filled(screen, Rounding::ZERO, Color32::from_black_alpha(210));
                painter.rect_stroke(screen.shrink(14.0), Rounding::same(10.0), stroke(2.0, ACCENT));
                painter.text(
                    screen.center(),
                    egui::Align2::CENTER_CENTER,
                    if self.page == Page::Launcher { "Suelta aquí los DLC (.pkg) o su carpeta" } else { "Suelta la carpeta del juego (CUSA00900), actualización 1.09 o DLC (.pkg)" },
                    egui::FontId::new(16.5, semi()),
                    INK,
                );
            }
        }
    }

    fn window_icon() -> egui::IconData {
        let n = 64usize;
        egui::IconData { rgba: art::emblem_rgba(n, true), width: n as u32, height: n as u32 }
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
        icons(plan);
        folder_links(plan)
    }

    fn detect_installed() -> Option<(PathBuf, String)> {
        let here = own_dir();
        if !here.as_os_str().is_empty() && install::is_installed(&here) {
            let ver = registry_installed()
                .filter(|(d, _)| d.to_string_lossy().eq_ignore_ascii_case(&here.to_string_lossy()))
                .map(|(_, v)| v)
                .unwrap_or_else(|| VERSION.to_string());
            return Some((here, ver));
        }
        registry_installed()
    }

    fn registry_installed() -> Option<(PathBuf, String)> {
        let hkcu = winreg::RegKey::predef(winreg::enums::HKEY_CURRENT_USER);
        for key in [REG_KEY, LEGACY_REG_KEY] {
            let Ok(k) = hkcu.open_subkey(key) else { continue };
            let Ok(loc) = k.get_value::<String, _>("InstallLocation") else { continue };
            let Ok(ver) = k.get_value::<String, _>("DisplayVersion") else { continue };
            let dir = PathBuf::from(loc);
            if install::is_installed(&dir) {
                return Some((dir, ver));
            }
        }
        None
    }

    fn own_dir() -> PathBuf {
        std::env::current_exe().ok().and_then(|e| e.parent().map(Path::to_path_buf)).unwrap_or_default()
    }

    fn play(dir: &Path) -> Result<(), String> {
        std::process::Command::new(dir.join("bbnative.exe"))
            .env("MP_NO_OFFER", "1")
            .env("THD_NO_OFFER", "1")
            .current_dir(dir)
            .spawn()
            .map(|_| ())
            .map_err(|e| format!("no se puede abrir Bloodborne: {e}"))
    }

    /// Baja y aplica la versión nueva. Devuelve false: la ventana sigue abierta para «Jugar» o «Cerrar».
    fn fetch(dir: &Path, wanted: Option<&str>, p: &Shared) -> Result<bool, String> {
        let say = |step: String, x: f32| {
            let mut g = p.lock().unwrap();
            g.fraction = x;
            g.log.push(step.clone());
            g.step = step;
        };
        if !install::is_installed(dir) {
            return Err(format!("en {} no hay ninguna instalación", dir.display()));
        }
        let local_override = std::env::var("MP_UPDATE_FROM").or_else(|_| std::env::var("THD_UPDATE_FROM"));
        let (data, r_version) = if let Ok(local) = local_override {
            say(format!("Copiando {local}"), 0.5);
            (std::fs::read(&local).map_err(|e| format!("{local}: {e}"))?, wanted.unwrap_or("nueva").to_string())
        } else {
            say("Buscando la última versión en GitHub".into(), 0.0);
            let r = update::release(wanted, &mut |n| say(format!("GitHub aún no da la versión nueva; otra vez ({n})"), 0.02))?;
            if !update::newer(&r.version, VERSION) {
                say(format!("Ya tienes la última versión ({VERSION})"), 1.0);
                return Ok(false);
            }
            say(format!("Descargando la versión {}", r.version), 0.05);
            let data = update::get(&r.url, r.size, &mut |n| p.lock().unwrap().fraction = 0.05 + 0.45 * n as f32 / r.size.max(1) as f32)?;
            update::verify(&data, &r)?;
            (data, r.version)
        };
        let new = dir.join("update");
        let _ = std::fs::remove_dir_all(&new);
        std::fs::create_dir_all(&new).map_err(|e| e.to_string())?;
        std::fs::write(new.join("Setup.exe"), &data).map_err(|e| format!("Setup.exe: {e}"))?;
        say("Aplicando la versión nueva".into(), 0.5);
        apply_behind(&new.join("Setup.exe"), dir, p)?;
        say(format!("Listo: versión {}", r_version), 1.0);
        p.lock().unwrap().version = Some(r_version);
        Ok(false)
    }

    /// Instala la versión nueva con su propio programa, sin ventana, y cuenta aquí su avance: el jugador ve una sola ventana de
    /// principio a fin. Antes esta se cerraba y la nueva abría la suya (#130).
    fn apply_behind(setup: &Path, dir: &Path, p: &Shared) -> Result<(), String> {
        use std::io::BufRead;
        use std::os::windows::process::CommandExt;
        let mut child = std::process::Command::new(setup)
            .arg("--apply-behind")
            .arg(dir)
            .stdout(std::process::Stdio::piped())
            .creation_flags(0x0800_0000) // CREATE_NO_WINDOW
            .spawn()
            .map_err(|e| format!("Windows no deja abrir el actualizador: {e}"))?;
        let mut error = None;
        for line in std::io::BufReader::new(child.stdout.take().unwrap()).lines().map_while(Result::ok) {
            let mut part = line.splitn(3, '\t');
            match (part.next(), part.next(), part.next()) {
                (Some("P"), Some(x), Some(step)) => {
                    let mut g = p.lock().unwrap();
                    g.fraction = 0.5 + 0.5 * x.parse::<f32>().unwrap_or(0.0);
                    g.step = step.into();
                }
                (Some("L"), Some(l), _) => p.lock().unwrap().log.push(l.into()),
                (Some("E"), Some(e), _) => error = Some(e.to_string()),
                _ => {}
            }
        }
        let status = child.wait().map_err(|e| e.to_string())?;
        match error {
            Some(e) => Err(e),
            None if !status.success() => Err(format!("el actualizador se cerró antes de terminar ({status})")),
            None => Ok(()),
        }
    }

    /// El otro lado de `apply_behind`: `Setup.exe --apply-behind CARPETA`. Si la ventana que mira se cierra, termina igual.
    fn apply_quiet(dir: PathBuf) -> ! {
        use std::io::Write;
        let shared: Shared = Arc::new(Mutex::new(Progress::default()));
        let work = std::thread::spawn({
            let (dir, shared) = (dir, shared.clone());
            move || apply(&dir, &shared, true)
        });
        let (mut logged, mut last) = (0, String::new());
        let mut tell = || {
            let g = shared.lock().unwrap().clone();
            let mut out = std::io::stdout().lock();
            for l in &g.log[logged..] {
                let _ = writeln!(out, "L\t{}", l.replace(['\t', '\r', '\n'], " "));
            }
            logged = g.log.len();
            let now = format!("P\t{:.3}\t{}", g.fraction, g.step);
            if now != last {
                let _ = writeln!(out, "{now}");
                last = now;
            }
            let _ = out.flush();
        };
        while !work.is_finished() {
            tell();
            std::thread::sleep(std::time::Duration::from_millis(60));
        }
        tell();
        let r = work.join().unwrap_or_else(|_| Err("el actualizador falló".into()));
        if let Err(e) = &r {
            let _ = writeln!(std::io::stdout(), "E\t{}", e.replace(['\t', '\r', '\n'], " "));
        }
        std::process::exit(r.is_err() as i32)
    }

    /// Abre el juego y espera a que su ventana esté en pantalla, para que no se vea el escritorio entre medias.
    fn open_game(dir: &Path) -> Result<(), String> {
        use windows_sys::Win32::UI::WindowsAndMessaging::{FindWindowW, IsWindowVisible};
        if std::env::var_os("MP_NO_PLAY").is_some() {
            return Ok(()); // las pruebas del actualizador, sin abrir el juego
        }
        play(dir)?;
        let class: Vec<u16> = "bbnative\0".encode_utf16().collect();
        let end = std::time::Instant::now() + std::time::Duration::from_secs(8);
        while std::time::Instant::now() < end {
            let w = unsafe { FindWindowW(class.as_ptr(), core::ptr::null()) };
            if !w.is_null() && unsafe { IsWindowVisible(w) } != 0 {
                break;
            }
            std::thread::sleep(std::time::Duration::from_millis(30));
        }
        Ok(())
    }

    /// `behind`: la ventana de la versión anterior sigue abierta, así que su Setup.exe está en uso y no se espera a que se libre;
    /// `swap` lo aparta con otro nombre, que Windows sí deja.
    fn apply(dir: &Path, p: &Shared, behind: bool) -> Result<(), String> {
        p.lock().unwrap().step = "Esperando a que se cierre el juego".into();
        let me = std::env::current_exe().unwrap_or_default();
        let target_setup = dir.join("Setup.exe");
        let is_self = matches!((std::fs::canonicalize(&me), std::fs::canonicalize(&target_setup)), (Ok(a), Ok(b)) if a == b);
        let mut locked = vec![dir.join("bbnative.exe"), dir.join("bbfxc.exe")];
        if !is_self && !behind {
            locked.push(target_setup);
        }
        update::wait_free(&locked, std::time::Duration::from_secs(60))?;
        let plan = update::plan_of(dir)?;
        let shaders = if update::shaders_current(dir) { 0.1 } else { 50.0 };
        install::run(
            &plan,
            p,
            &[
                ("Revisando los shaders", shaders, &update_shaders),
                ("Actualizando ejecutables e iconos", 1.0, &swap_program),
                ("Actualizando accesos directos y registro", 0.2, &repair),
            ],
        )
    }

    fn update_shaders(plan: &Plan, p: &Shared) -> Result<(), String> {
        if update::shaders_current(&plan.target) {
            p.lock().unwrap().log.push("  no cambian: no hace falta volver a compilar".into());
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
            let data = std::fs::read(&me).map_err(|e| format!("Setup.exe: {e}"))?;
            update::swap(&at("Setup.exe"), &at("Setup.prev.exe"), &data, std::time::Duration::from_millis(500))?;
        }
        icons(plan);
        Ok(())
    }

    fn repair(plan: &Plan, p: &Shared) -> Result<(), String> {
        icons(plan);
        if let Err(e) = folder_links(plan) {
            p.lock().unwrap().log.push(format!("  {e}"));
        }

        let old_list = std::fs::read_to_string(plan.target.join("shortcuts.txt")).unwrap_or_default();
        let mut dirs: Vec<PathBuf> = Vec::new();
        for line in old_list.lines().map(str::trim).filter(|l| !l.is_empty()) {
            let link_path = Path::new(line);
            if link_path.file_name().is_some_and(|n| n.to_string_lossy().eq_ignore_ascii_case("The Hunter's Dream.lnk")) {
                let _ = std::fs::remove_file(link_path);
            }
            if let Some(parent) = link_path.parent() {
                if !dirs.iter().any(|d| d.to_string_lossy().eq_ignore_ascii_case(&parent.to_string_lossy())) {
                    dirs.push(parent.to_path_buf());
                }
            }
        }

        let mut recorded = Vec::new();
        for dir in &dirs {
            match create_shortcut_pair(plan, dir) {
                Ok(created) => {
                    for c in created {
                        recorded.push(c.display().to_string());
                    }
                }
                Err(e) => p.lock().unwrap().log.push(format!("  {e}")),
            }
        }
        if !recorded.is_empty() {
            let _ = std::fs::write(plan.target.join("shortcuts.txt"), recorded.join("\n"));
        }

        if registry_installed().is_some_and(|(dir, _)| dir.to_string_lossy().eq_ignore_ascii_case(&plan.target.to_string_lossy())) {
            let _ = uninstall::unregister(LEGACY_REG_KEY, &plan.target);
            register(plan, p)?;
        }
        Ok(())
    }

    fn icons(plan: &Plan) {
        if let Ok(ico) = art::launcher_ico() {
            let _ = std::fs::write(plan.target.join("launcher.ico"), ico);
        }
        if let Ok(png) = std::fs::read(install::game_file(plan, "sce_sys/icon0.png")) {
            let _ = std::fs::write(plan.target.join("game.ico"), art::png_to_ico(&png));
        }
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

    fn write_lnk(exe: &Path, work_dir: &Path, args: Option<&str>, title: &str, icon_file: Option<&Path>, at: &Path) -> Result<(), String> {
        let mut l = mslnk::ShellLink::new(exe).map_err(|e| e.to_string())?;
        l.set_working_dir(Some(work_dir.display().to_string()));
        if let Some(a) = args {
            l.set_arguments(Some(a.to_string()));
        }
        l.set_name(Some(title.to_string()));
        if let Some(ico) = icon_file.filter(|p| p.exists()) {
            l.set_icon_location(Some(ico.display().to_string()));
        }
        l.create_lnk(at).map_err(|e| format!("{}: {e}", at.display()))
    }

    fn create_shortcut_pair(plan: &Plan, dir: &Path) -> Result<Vec<PathBuf>, String> {
        let game_ico = if plan.target.join("game.ico").exists() {
            plan.target.join("game.ico")
        } else {
            plan.target.join("launcher.ico")
        };
        let launcher_ico = plan.target.join("launcher.ico");

        let bb_at = dir.join(format!("{GAME_NAME}.lnk"));
        write_lnk(&plan.target.join("bbnative.exe"), &plan.target, None, GAME_NAME, Some(&game_ico), &bb_at)?;

        let mp_at = dir.join(format!("{APP}.lnk"));
        write_lnk(&plan.target.join("Setup.exe"), &plan.target, None, APP, Some(&launcher_ico), &mp_at)?;

        Ok(vec![bb_at, mp_at])
    }

    fn folder_links(plan: &Plan) -> Result<(), String> {
        let launcher_ico = plan.target.join("launcher.ico");
        write_lnk(
            &plan.target.join("Setup.exe"),
            &plan.target,
            None,
            APP,
            Some(&launcher_ico),
            &plan.target.join(uninstall::LAUNCHER_LINK),
        )?;
        write_lnk(
            &plan.target.join("Setup.exe"),
            &plan.target,
            Some("--uninstall"),
            &format!("Desinstalar {APP}"),
            Some(&launcher_ico),
            &plan.target.join(uninstall::LINK),
        )
    }

    /// `--preview … install CARPETA`: instala sin crear accesos ni registrarse en Windows.
    static TRIAL: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

    fn shortcuts(plan: &Plan, p: &Shared) -> Result<(), String> {
        if TRIAL.load(std::sync::atomic::Ordering::Relaxed) {
            return Ok(());
        }
        let mut list = Vec::new();
        for dir in shortcut_dirs(plan) {
            for at in create_shortcut_pair(plan, &dir)? {
                p.lock().unwrap().log.push(format!("Acceso directo: {}", at.display()));
                list.push(at.display().to_string());
            }
        }
        std::fs::write(plan.target.join("shortcuts.txt"), list.join("\n")).map_err(|e| e.to_string())
    }

    fn register(plan: &Plan, _: &Shared) -> Result<(), String> {
        if TRIAL.load(std::sync::atomic::Ordering::Relaxed) {
            return Ok(());
        }
        let _ = uninstall::unregister(LEGACY_REG_KEY, &plan.target);
        let hkcu = winreg::RegKey::predef(winreg::enums::HKEY_CURRENT_USER);
        let (k, _) = hkcu.create_subkey(REG_KEY).map_err(|e| e.to_string())?;
        let dir = plan.target.display().to_string();
        let set = |n: &str, v: &str| k.set_value(n, &v.to_string()).map_err(|e| e.to_string());
        let icon_name = if plan.target.join("launcher.ico").exists() { "launcher.ico" } else { "game.ico" };
        set("DisplayName", APP)?;
        set("DisplayVersion", VERSION)?;
        set("Publisher", APP)?;
        set("InstallLocation", &dir)?;
        set("DisplayIcon", &format!("{dir}\\{icon_name}"))?;
        set("UninstallString", &format!("\"{dir}\\Setup.exe\" --uninstall"))?;
        k.set_value("NoModify", &1u32).map_err(|e| e.to_string())?;
        k.set_value("NoRepair", &1u32).map_err(|e| e.to_string())
    }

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
        let steps: [(&str, f32, &dyn Fn(&Plan, &Shared) -> Result<(), String>); 2] = [
            ("Copiando el programa y los iconos", 1.0, &copy_program),
            ("Preparando los shaders para tu tarjeta gráfica", 20.0, &crate::shaders_step),
        ];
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
        if args.len() == 2 && args[0] == "--apply-behind" {
            apply_quiet(PathBuf::from(&args[1]));
        }
        if args == ["--uninstall", "--quiet"] {
            let mut u = Uninstall::new(own_dir());
            u.run();
            erase_me();
            std::process::exit(!matches!(u.result, Some(Ok(_))) as i32)
        }
        let options = eframe::NativeOptions {
            viewport: egui::ViewportBuilder::default()
                .with_title(APP)
                .with_inner_size([880.0, 660.0])
                .with_min_inner_size([720.0, 500.0])
                .with_resizable(true)
                .with_maximize_button(true)
                .with_drag_and_drop(true)
                .with_icon(Arc::new(window_icon())),
            ..Default::default()
        };
        let r = eframe::run_native(APP, options, Box::new(|cc| Ok(Box::new(App::new(cc)))));
        erase_me();
        r
    }

    fn erase_me() {
        if let Some(me) = ERASE.lock().unwrap().take() {
            let _ = uninstall::erase_later(&me);
        }
    }
}

#[cfg(windows)]
fn shaders_step(plan: &thd::install::Plan, p: &thd::install::Shared) -> Result<(), String> {
    if let Some(dir) = win::SHADERS_FROM.lock().unwrap().clone() {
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

#[cfg(windows)]
fn bbfxc_run(exe: &std::path::Path, dir: &std::path::Path, pak: &std::path::Path, progress: &mut dyn FnMut(f32)) -> Result<String, String> {
    use std::io::BufRead;
    use std::os::windows::process::CommandExt;
    let total = std::fs::read_to_string(dir.join("list.tsv")).map(|t| t.lines().count()).unwrap_or(1).max(1);
    let mut child = std::process::Command::new(exe)
        .arg(dir)
        .arg(pak)
        .stdout(std::process::Stdio::piped())
        .creation_flags(0x0800_0000)
        .spawn()
        .map_err(|e| format!("bbfxc.exe: {e}"))?;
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
