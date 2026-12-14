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

    // Paleta nocturna de alto contraste: obsidiana profunda, marfil cálido, latón de lámpara y matiz luna de sangre.
    const BG: Color32 = Color32::from_rgb(13, 13, 17);
    const SURFACE: Color32 = Color32::from_rgb(21, 21, 27);
    const SURFACE_HI: Color32 = Color32::from_rgb(29, 28, 37);
    const SURFACE_HOVER: Color32 = Color32::from_rgb(40, 38, 50);
    const LINE: Color32 = Color32::from_rgb(52, 50, 62);
    const LINE_GOLD: Color32 = Color32::from_rgb(122, 98, 56);
    const INK: Color32 = Color32::from_rgb(238, 234, 226);
    const MUTED: Color32 = Color32::from_rgb(176, 172, 180);
    const SUBTLE: Color32 = Color32::from_rgb(142, 138, 148);
    const ACCENT: Color32 = Color32::from_rgb(212, 174, 100);
    const ACCENT_BG: Color32 = Color32::from_rgb(54, 44, 26);
    const ACCENT_INK: Color32 = Color32::from_rgb(22, 17, 9);
    const CRIMSON: Color32 = Color32::from_rgb(164, 52, 60);
    const OK: Color32 = Color32::from_rgb(128, 202, 136);
    const WARN: Color32 = Color32::from_rgb(230, 182, 94);
    const BAD: Color32 = Color32::from_rgb(236, 118, 108);

    #[derive(PartialEq, Clone, Copy)]
    enum Page {
        Setup,
        Launcher,
        Offer,
        Work,
    }

    #[derive(PartialEq, Clone, Copy)]
    enum Tab {
        Display = 0,
        Image = 1,
        Files = 2,
    }

    impl Tab {
        const ALL: [Tab; 3] = [Tab::Display, Tab::Image, Tab::Files];

        fn label(self) -> &'static str {
            match self {
                Tab::Display => "Pantalla y rendimiento",
                Tab::Image => "Imagen y mando",
                Tab::Files => "Archivos y partidas",
            }
        }

        fn shift(self, delta: i32) -> Self {
            let idx = (self as i32 + delta).rem_euclid(3);
            Self::ALL[idx as usize]
        }
    }

    /// Qué se está haciendo en la página de trabajo.
    #[derive(PartialEq, Clone)]
    enum Job {
        Install,
        Fetch(PathBuf),
        Apply { dir: PathBuf, reopen: bool },
    }

    impl Job {
        fn updating(&self) -> Option<&Path> {
            match self {
                Job::Install => None,
                Job::Fetch(dir) | Job::Apply { dir, .. } => Some(dir),
            }
        }
    }

    #[derive(PartialEq, Clone, Copy)]
    enum Slot {
        Game,
        Patch,
        Dlc,
    }

    /// Estado del mando XInput leído en segundo plano para no frenar la ventana cuando no hay mando conectado.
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
    }

    impl Uninstall {
        fn new(dir: PathBuf) -> Self {
            Uninstall { dir, keep: true, result: None }
        }

        fn run(&mut self) {
            let me = std::env::current_exe().unwrap_or_default();
            let r = uninstall::remove(&self.dir, &me, self.keep, &|dir| {
                let _ = uninstall::unregister(LEGACY_REG_KEY, dir);
                uninstall::unregister(REG_KEY, dir)
            });
            if r.as_ref().is_ok_and(|r| r.me_left) {
                *ERASE.lock().unwrap() = Some(me);
            }
            self.result = Some(r);
        }
    }

    static ERASE: Mutex<Option<PathBuf>> = Mutex::new(None);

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
        start_menu: bool,
        progress: Option<Shared>,
        uninstall: Option<Uninstall>,
        notice: Option<String>,
        toast: Option<Toast>,
        details: bool,
        job: Job,
        installed: Option<(PathBuf, String)>,
        offer: String,
        remote_update: Arc<Mutex<Option<String>>>,
        update_checked: bool,
        settings: Settings,
        monitors: i32,
        backups: Vec<BackupInfo>,
        confirm_restore: Option<BackupInfo>,
        hero_cache: Option<(String, Option<egui::TextureHandle>)>,
        pad_state: Arc<Mutex<PadSnapshot>>,
        prev_pad_buttons: u16,
        pad_row: usize,
        just_installed: bool,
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

    /// Tipografía: Segoe UI para controles y lectura, más una serif clásica de Windows (Constantia / Palatino / Georgia) para títulos.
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

    fn pressed(ui: &egui::Ui, r: egui::Response) -> bool {
        if r.has_focus() {
            ui.painter().rect_stroke(r.rect.expand(2.0), Rounding::same(8.0), stroke(1.5, ACCENT));
        }
        r.clicked()
    }

    fn primary(ui: &mut egui::Ui, enabled: bool, label: &str, width: f32) -> bool {
        let text = RichText::new(label).family(semi()).size(15.0).color(if enabled { ACCENT_INK } else { SUBTLE });
        let b = egui::Button::new(text)
            .fill(if enabled { ACCENT } else { SURFACE_HI })
            .stroke(if enabled { Stroke::NONE } else { stroke(1.0, LINE) })
            .rounding(Rounding::same(6.0))
            .min_size(egui::vec2(width, 40.0));
        let r = ui.add_enabled(enabled, b).on_hover_cursor(egui::CursorIcon::PointingHand);
        pressed(ui, r)
    }

    fn secondary(ui: &mut egui::Ui, label: &str, width: f32) -> bool {
        let b = egui::Button::new(RichText::new(label).size(13.5).color(INK))
            .fill(SURFACE_HI)
            .stroke(stroke(1.0, LINE))
            .rounding(Rounding::same(6.0))
            .min_size(egui::vec2(width, 32.0));
        let r = ui.add(b).on_hover_cursor(egui::CursorIcon::PointingHand);
        pressed(ui, r)
    }

    fn ghost_button(ui: &mut egui::Ui, label: &str, color: Color32) -> bool {
        let b = egui::Button::new(RichText::new(label).size(13.0).color(color))
            .fill(Color32::TRANSPARENT)
            .stroke(stroke(1.0, LINE))
            .rounding(Rounding::same(6.0))
            .min_size(egui::vec2(0.0, 28.0));
        let r = ui.add(b).on_hover_cursor(egui::CursorIcon::PointingHand);
        pressed(ui, r)
    }

    /// Píldora informativa pequeña (estado de versión, DLC o perfil activo).
    fn badge_pill(ui: &mut egui::Ui, text: &str, fg: Color32, bg: Color32, border: Color32) {
        egui::Frame::none()
            .fill(bg)
            .stroke(stroke(1.0, border))
            .rounding(Rounding::same(12.0))
            .inner_margin(egui::Margin::symmetric(9.0, 3.0))
            .show(ui, |ui| {
                ui.label(RichText::new(text).family(semi()).size(11.5).color(fg));
            });
    }

    /// Fila de opción con título, explicación breve y selector segmentado de un clic.
    fn setting_pills<T: Copy + PartialEq>(
        ui: &mut egui::Ui,
        title: &str,
        help: &str,
        current: T,
        options: &[(T, &str)],
        pad_focused: bool,
    ) -> Option<T> {
        let mut chosen = None;
        let border = if pad_focused { ACCENT } else { LINE };
        egui::Frame::none()
            .fill(SURFACE)
            .stroke(stroke(if pad_focused { 1.5 } else { 1.0 }, border))
            .rounding(Rounding::same(8.0))
            .inner_margin(egui::Margin::symmetric(14.0, 10.0))
            .show(ui, |ui| {
                ui.set_width(ui.available_width());
                ui.horizontal(|ui| {
                    ui.vertical(|ui| {
                        ui.set_max_width((ui.available_width() - 380.0).max(175.0));
                        ui.label(strong(title, 14.5));
                        if !help.is_empty() {
                            ui.add(egui::Label::new(RichText::new(help).size(12.5).color(MUTED)).wrap());
                        }
                    });
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        egui::Frame::none()
                            .fill(BG)
                            .stroke(stroke(1.0, LINE))
                            .rounding(Rounding::same(6.0))
                            .inner_margin(egui::Margin::same(3.0))
                            .show(ui, |ui| {
                                ui.spacing_mut().item_spacing.x = 3.0;
                                for &(val, label) in options.iter().rev() {
                                    let active = val == current;
                                    let fill = if active { ACCENT_BG } else { Color32::TRANSPARENT };
                                    let st = if active { stroke(1.0, ACCENT) } else { Stroke::NONE };
                                    let fg = if active { ACCENT } else { MUTED };
                                    let btn = egui::Button::new(RichText::new(label).family(if active { semi() } else { egui::FontFamily::Proportional }).size(12.5).color(fg))
                                        .fill(fill)
                                        .stroke(st)
                                        .rounding(Rounding::same(4.0))
                                        .min_size(egui::vec2(56.0, 26.0));
                                    let resp = ui.add(btn).on_hover_cursor(egui::CursorIcon::PointingHand);
                                    if resp.clicked() && !active {
                                        chosen = Some(val);
                                    }
                                }
                            });
                    });
                });
            });
        chosen
    }

    /// Dibuja la geometría de reloj astral y luna creciente en la esquina derecha de la cabecera.
    fn paint_astral_dial(painter: &egui::Painter, rect: Rect) {
        let painter = painter.with_clip_rect(rect);
        let center = Pos2::new(rect.right() - 122.0, rect.top() + 56.0);

        // Resplandor sutil luna de sangre + latón
        painter.circle_filled(center, 92.0, Color32::from_rgba_unmultiplied(164, 52, 60, 14));
        painter.circle_filled(center, 58.0, Color32::from_rgba_unmultiplied(212, 174, 100, 14));

        // Anillos concéntricos del reloj astral
        painter.circle_stroke(center, 82.0, stroke(1.0, Color32::from_rgba_unmultiplied(212, 174, 100, 32)));
        painter.circle_stroke(center, 62.0, stroke(1.0, Color32::from_rgba_unmultiplied(212, 174, 100, 48)));
        painter.circle_stroke(center, 43.0, stroke(0.8, Color32::from_rgba_unmultiplied(176, 172, 180, 28)));

        // 12 marcas horarias radiales
        for i in 0..24 {
            let angle = (i as f32) * std::f32::consts::TAU / 24.0;
            let (sin, cos) = angle.sin_cos();
            let major = i % 2 == 0;
            let cardinal = i % 6 == 0;
            let r0 = if cardinal { 55.0 } else if major { 63.0 } else { 71.0 };
            let r1 = if cardinal { 86.0 } else { 81.0 };
            let alpha = if cardinal { 76 } else if major { 46 } else { 24 };
            let p0 = Pos2::new(center.x + cos * r0, center.y + sin * r0);
            let p1 = Pos2::new(center.x + cos * r1, center.y + sin * r1);
            painter.line_segment([p0, p1], stroke(if cardinal { 1.3 } else { 0.9 }, Color32::from_rgba_unmultiplied(212, 174, 100, alpha)));
        }

        // Luna creciente central
        painter.circle_filled(center, 22.0, Color32::from_rgba_unmultiplied(216, 180, 108, 175));
        painter.circle_filled(Pos2::new(center.x + 8.5, center.y - 5.5), 18.8, BG);
        painter.circle_stroke(center, 22.0, stroke(0.8, Color32::from_rgba_unmultiplied(238, 214, 154, 90)));
    }

    impl App {
        fn new(cc: &eframe::CreationContext) -> Self {
            fonts(&cc.egui_ctx);
            let mut style = (*cc.egui_ctx.style()).clone();
            let mut v = egui::Visuals::dark();
            v.panel_fill = BG;
            v.window_fill = SURFACE;
            v.extreme_bg_color = BG;
            v.override_text_color = Some(INK);
            v.selection.bg_fill = ACCENT.linear_multiply(0.38);
            v.selection.stroke = Stroke::new(1.0_f32, ACCENT);
            v.hyperlink_color = ACCENT;
            v.widgets.inactive.bg_fill = SURFACE_HI;
            v.widgets.inactive.weak_bg_fill = SURFACE_HI;
            v.widgets.inactive.bg_stroke = Stroke::new(1.0_f32, LINE);
            v.widgets.hovered.bg_fill = SURFACE_HOVER;
            v.widgets.hovered.weak_bg_fill = SURFACE_HOVER;
            v.widgets.hovered.bg_stroke = Stroke::new(1.0_f32, ACCENT.linear_multiply(0.75));
            v.widgets.active.bg_fill = SURFACE_HOVER;
            v.widgets.active.weak_bg_fill = SURFACE_HOVER;
            style.visuals = v;
            style.spacing.item_spacing = egui::vec2(8.0, 6.0);
            style.spacing.button_padding = egui::vec2(12.0, 5.0);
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
                tab: Tab::Display,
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
                toast: None,
                details: false,
                job: Job::Install,
                installed: None,
                offer: String::new(),
                remote_update: Arc::new(Mutex::new(None)),
                update_checked: false,
                settings: Settings::default(),
                monitors: monitor_count(),
                backups: Vec::new(),
                confirm_restore: None,
                hero_cache: None,
                pad_state,
                prev_pad_buttons: 0,
                pad_row: 0,
                just_installed: false,
            };

            match args.get(1).map(String::as_str) {
                Some("--update") => app.start_update(Job::Fetch(own_dir()), &cc.egui_ctx),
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

            // --preview JUEGO [DLC] [setup|work|done|launcher|image|files|offer]: vistas para capturas y pruebas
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
                    Some("done") | Some("launcher") => {
                        app.installed = Some((PathBuf::from(&app.target), VERSION.into()));
                        app.just_installed = args.get(4).map(String::as_str) == Some("done");
                        app.page = Page::Launcher;
                    }
                    Some("image") => {
                        app.installed = Some((PathBuf::from(&app.target), VERSION.into()));
                        app.tab = Tab::Image;
                        app.page = Page::Launcher;
                    }
                    Some("files") => {
                        app.installed = Some((PathBuf::from(&app.target), VERSION.into()));
                        app.tab = Tab::Files;
                        app.page = Page::Launcher;
                    }
                    Some("offer") => {
                        app.offer = "0.4.0".into();
                        app.page = Page::Offer;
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

        fn save_settings(&mut self) {
            let path = Path::new(&self.target).join("settings.ini");
            if let Err(e) = self.settings.save(&path) {
                self.toast = Some(Toast { text: format!("No se pudieron guardar los ajustes: {e}"), color: BAD });
            }
        }

        fn set(&mut self, slot: Slot, path: String) {
            let p = Path::new(&path);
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
                start_menu: self.start_menu,
            }
        }

        fn start_install(&mut self) {
            self.target = own_folder(&self.target);
            let shared: Shared = Arc::new(Mutex::new(Progress::default()));
            self.progress = Some(shared.clone());
            self.job = Job::Install;
            let plan = self.plan();
            let initial_settings = self.settings.clone();
            std::thread::spawn(move || {
                let steps: [(&str, f32, &dyn Fn(&Plan, &Shared) -> Result<(), String>); 4] = [
                    ("Copiando el programa y los iconos", 1.0, &copy_program),
                    ("Preparando los shaders para tu tarjeta gráfica", 20.0, &crate::shaders_step),
                    ("Creando los accesos directos (Bloodborne y Moon Presence)", 0.5, &shortcuts),
                    ("Registrando la instalación en Windows", 0.5, &register),
                ];
                let r = install::run(&plan, &shared, &steps).and_then(|_| {
                    let s_path = plan.target.join("settings.ini");
                    if !s_path.exists() {
                        initial_settings.save(&s_path)?;
                    }
                    Ok(())
                });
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

        fn hero_texture(&mut self, ctx: &egui::Context, w: usize, h: usize) -> Option<egui::TextureHandle> {
            let key = format!("{}|{}|{}x{}", self.game, self.patch, w, h);
            if self.hero_cache.as_ref().is_none_or(|(k, _)| k != &key) {
                let tex = (!self.game.is_empty()).then(|| {
                    let patch = (!self.patch.is_empty()).then(|| Path::new(self.patch.as_str()));
                    let rgba = art::load_hero_backdrop(Path::new(&self.game), patch, w, h)?;
                    let img = egui::ColorImage::from_rgba_unmultiplied([w, h], &rgba);
                    Some(ctx.load_texture("hero-backdrop", img, egui::TextureOptions::LINEAR))
                }).flatten();
                self.hero_cache = Some((key, tex));
            }
            self.hero_cache.as_ref().and_then(|(_, t)| t.clone())
        }

        fn draw_hero(&mut self, ui: &mut egui::Ui, ctx: &egui::Context, pad_connected: bool) {
            let is_launcher = self.page == Page::Launcher && self.uninstall.is_none();
            let height = if is_launcher { 136.0 } else { 96.0 };
            let width = ui.available_width();
            let (rect, _) = ui.allocate_exact_size(Vec2::new(width, height), egui::Sense::hover());

            // Capa 1: fondo oscuro + imagen local sce_sys/pic1.png de la copia del jugador (si ya está configurada)
            ui.painter().rect_filled(rect, Rounding::ZERO, SURFACE);
            if let Some(tex) = self.hero_texture(ctx, 860, height as usize) {
                ui.painter().image(
                    tex.id(),
                    rect,
                    Rect::from_min_max(Pos2::ZERO, Pos2::new(1.0, 1.0)),
                    Color32::WHITE,
                );
            } else {
                let top_band = Rect::from_min_size(rect.min, Vec2::new(rect.width(), rect.height() * 0.65));
                ui.painter().rect_filled(top_band, Rounding::ZERO, Color32::from_rgba_unmultiplied(32, 28, 38, 90));
            }

            // Capa 2: geometría del reloj astral y luna creciente
            paint_astral_dial(ui.painter(), rect);

            // Línea divisoria inferior de latón tenue
            ui.painter().line_segment(
                [Pos2::new(rect.left(), rect.bottom() - 1.0), Pos2::new(rect.right(), rect.bottom() - 1.0)],
                stroke(1.0, LINE),
            );

            // Capa 3: título editorial y metadatos de estado
            let top_rect = Rect::from_min_max(
                Pos2::new(rect.left() + 28.0, rect.top() + 15.0),
                Pos2::new(rect.right() - 28.0, if is_launcher { rect.bottom() - 36.0 } else { rect.bottom() - 8.0 }),
            );
            ui.allocate_new_ui(egui::UiBuilder::new().max_rect(top_rect), |ui| {
                ui.horizontal(|ui| {
                    ui.label(display_title(APP, 28.0));
                    ui.add_space(6.0);
                    let ver = match &self.installed {
                        Some((_, v)) if v != VERSION => format!("v{v} (instalador v{VERSION})"),
                        _ => format!("v{VERSION}"),
                    };
                    ui.label(RichText::new(ver).size(12.5).color(SUBTLE));
                });

                if is_launcher {
                    ui.add_space(2.0);
                    ui.horizontal(|ui| {
                        ui.spacing_mut().item_spacing.x = 6.0;
                        let res_label = match self.settings.resolution {
                            1440 => "2560×1440 (2K)",
                            2160 => "3840×2160 (4K)",
                            _ => "1920×1080 (Full HD)",
                        };
                        badge_pill(
                            ui,
                            &format!("{res_label} · {} FPS", self.settings.fps),
                            ACCENT,
                            ACCENT_BG,
                            LINE_GOLD,
                        );
                        if self.game_is_109() || self.patch_check == Some(Eboot::Ok109) {
                            badge_pill(ui, "✔ Bloodborne 1.09", OK, Color32::from_rgba_unmultiplied(36, 68, 42, 130), Color32::from_rgba_unmultiplied(128, 202, 136, 90));
                        }
                        if let Some((dlcs, _)) = &self.dlc_found {
                            if !dlcs.is_empty() {
                                let label = if dlcs.iter().any(|d| d.title.contains("Old Hunters") || d.label.contains("03")) {
                                    "✦ The Old Hunters"
                                } else {
                                    "✦ DLC activo"
                                };
                                badge_pill(ui, label, INK, SURFACE_HI, LINE);
                            }
                        }
                    });
                } else {
                    let sub = if self.uninstall.is_some() {
                        "Desinstalación limpia de archivos y accesos directos"
                    } else {
                        match self.page {
                            Page::Setup => "Prepara Bloodborne en PC a partir de tu propia copia volcada de PS4",
                            Page::Offer => "Actualización automática de Moon Presence",
                            Page::Work => "Preparando archivos y shaders de Direct3D 11",
                            Page::Launcher => "",
                        }
                    };
                    ui.label(RichText::new(sub).size(13.5).color(MUTED));
                }
            });

            // Pestañas ancladas con precisión al borde inferior de la cabecera
            if is_launcher {
                let tabs_rect = Rect::from_min_max(
                    Pos2::new(rect.left() + 28.0, rect.bottom() - 32.0),
                    Pos2::new(rect.right() - 28.0, rect.bottom() - 1.0),
                );
                ui.allocate_new_ui(egui::UiBuilder::new().max_rect(tabs_rect), |ui| {
                    ui.horizontal(|ui| {
                        ui.spacing_mut().item_spacing.x = 6.0;
                        if pad_connected {
                            ui.label(RichText::new("‹ LB").family(semi()).size(11.5).color(ACCENT));
                            ui.add_space(2.0);
                        }
                        for t in Tab::ALL {
                            let active = self.tab == t;
                            let fg = if active { INK } else { MUTED };
                            let fill = if active { SURFACE_HI } else { Color32::TRANSPARENT };
                            let btn = egui::Button::new(RichText::new(t.label()).family(if active { semi() } else { egui::FontFamily::Proportional }).size(13.5).color(fg))
                                .fill(fill)
                                .stroke(Stroke::NONE)
                                .rounding(Rounding { nw: 6.0, ne: 6.0, sw: 0.0, se: 0.0 })
                                .min_size(Vec2::new(158.0, 31.0));
                            let r = ui.add(btn).on_hover_cursor(egui::CursorIcon::PointingHand);
                            if active {
                                ui.painter().line_segment(
                                    [Pos2::new(r.rect.left() + 6.0, rect.bottom() - 1.0), Pos2::new(r.rect.right() - 6.0, rect.bottom() - 1.0)],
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
                            ui.add_space(2.0);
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
            if down & XINPUT_LB != 0 {
                self.tab = self.tab.shift(-1);
                self.pad_row = 0;
                return;
            }
            if down & XINPUT_RB != 0 {
                self.tab = self.tab.shift(1);
                self.pad_row = 0;
                return;
            }
            if down & XINPUT_START != 0 {
                if play(Path::new(&self.target)).is_ok() {
                    ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                }
                return;
            }
            let row_count = match self.tab {
                Tab::Display => if self.monitors.max(self.settings.monitor) > 1 { 5 } else { 4 },
                Tab::Image => 6,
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
                (Tab::Display, 0) => self.settings.resolution = cycle(self.settings.resolution, &[1080, 1440, 2160]),
                (Tab::Display, 1) => self.settings.fps = cycle(self.settings.fps, &[30, 60]),
                (Tab::Display, 2) => self.settings.window = cycle(self.settings.window, &[0, 1]),
                (Tab::Display, 3) => self.settings.scaling = cycle(self.settings.scaling, &[0, 1]),
                (Tab::Display, 4) => {
                    let total = self.monitors.max(self.settings.monitor);
                    let list: Vec<i32> = (1..=total).collect();
                    self.settings.monitor = cycle(self.settings.monitor, &list);
                }
                (Tab::Image, 0) => {
                    let next = match self.settings.preset() {
                        VisualPreset::Original => VisualPreset::Enhanced,
                        _ => VisualPreset::Original,
                    };
                    self.settings.apply_preset(next);
                }
                (Tab::Image, 1) => self.settings.anisotropy = cycle(self.settings.anisotropy, &[0, 8, 16]),
                (Tab::Image, 2) => self.settings.motion_blur = !self.settings.motion_blur,
                (Tab::Image, 3) => self.settings.aberration = !self.settings.aberration,
                (Tab::Image, 4) => {
                    self.settings.buttons = match (self.settings.buttons, dir >= 0) {
                        (Buttons::Auto, true) => Buttons::Xbox,
                        (Buttons::Xbox, true) => Buttons::Ps4,
                        (Buttons::Ps4, true) => Buttons::Auto,
                        (Buttons::Auto, false) => Buttons::Ps4,
                        (Buttons::Xbox, false) => Buttons::Auto,
                        (Buttons::Ps4, false) => Buttons::Xbox,
                    };
                }
                (Tab::Image, 5) => self.settings.overlay = cycle(self.settings.overlay, &[0, 1, 2, 3]),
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
            // 1. Aviso tras instalar o mensaje temporal
            if self.just_installed {
                egui::Frame::none()
                    .fill(Color32::from_rgba_unmultiplied(36, 68, 42, 115))
                    .stroke(stroke(1.0, Color32::from_rgba_unmultiplied(128, 202, 136, 110)))
                    .rounding(Rounding::same(8.0))
                    .inner_margin(egui::Margin::symmetric(14.0, 9.0))
                    .show(ui, |ui| {
                        ui.set_width(ui.available_width());
                        ui.horizontal(|ui| {
                            ui.label(RichText::new("✔ Instalación completada.").family(semi()).size(13.0).color(OK));
                            ui.label(RichText::new("Se han creado los accesos «Bloodborne» (juego directo) y «Moon Presence» (este lanzador).").size(12.5).color(INK));
                        });
                    });
                ui.add_space(6.0);
            }

            // 2. Si el Setup.exe abierto es más nuevo o más viejo que la carpeta registrada, o si GitHub tiene versión nueva
            let local_diff = self.installed.as_ref().and_then(|(_, inst_ver)| {
                if update::newer(VERSION, inst_ver) {
                    Some((format!("Este instalador trae la versión {VERSION} (tienes la {inst_ver})"), "Actualizar ahora", true))
                } else if !update::shaders_current(Path::new(&self.target)) {
                    Some(("Faltan shaders compilados o cambiaron en esta versión.".into(), "Preparar shaders", true))
                } else {
                    None
                }
            });
            let remote_new = self.remote_update.lock().unwrap().clone();

            if let Some((msg, btn_label, _)) = local_diff {
                let dir = PathBuf::from(&self.target);
                egui::Frame::none()
                    .fill(ACCENT_BG)
                    .stroke(stroke(1.0, ACCENT))
                    .rounding(Rounding::same(8.0))
                    .inner_margin(egui::Margin::symmetric(14.0, 8.0))
                    .show(ui, |ui| {
                        ui.set_width(ui.available_width());
                        ui.horizontal(|ui| {
                            ui.label(RichText::new(format!("✦  {msg}")).family(semi()).size(13.0).color(INK));
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                if secondary(ui, btn_label, 140.0) {
                                    self.start_update(Job::Apply { dir, reopen: false }, ctx);
                                }
                            });
                        });
                    });
                ui.add_space(6.0);
            } else if let Some(new_ver) = remote_new {
                let dir = PathBuf::from(&self.target);
                egui::Frame::none()
                    .fill(ACCENT_BG)
                    .stroke(stroke(1.0, ACCENT))
                    .rounding(Rounding::same(8.0))
                    .inner_margin(egui::Margin::symmetric(14.0, 8.0))
                    .show(ui, |ui| {
                        ui.set_width(ui.available_width());
                        ui.horizontal(|ui| {
                            ui.label(RichText::new(format!("✦  Versión {new_ver} disponible")).family(semi()).size(13.5).color(ACCENT));
                            ui.label(RichText::new("· Tus partidas y ajustes se conservan intactos.").size(12.5).color(MUTED));
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                if secondary(ui, "Actualizar y jugar", 148.0) {
                                    self.start_update(Job::Fetch(dir), ctx);
                                }
                            });
                        });
                    });
                ui.add_space(6.0);
            }

            if let Some(t) = &self.toast {
                let mut clear = false;
                egui::Frame::none()
                    .fill(SURFACE_HI)
                    .stroke(stroke(1.0, t.color.linear_multiply(0.65)))
                    .rounding(Rounding::same(8.0))
                    .inner_margin(egui::Margin::symmetric(14.0, 8.0))
                    .show(ui, |ui| {
                        ui.set_width(ui.available_width());
                        ui.horizontal(|ui| {
                            ui.label(RichText::new(&t.text).size(13.0).color(t.color));
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                if ghost_button(ui, "Cerrar", MUTED) {
                                    clear = true;
                                }
                            });
                        });
                    });
                if clear {
                    self.toast = None;
                }
                ui.add_space(6.0);
            }
        }

        fn launcher_display_tab(&mut self, ui: &mut egui::Ui, pad_on: bool) {
            let mut changed = false;
            if let Some(v) = setting_pills(
                ui,
                "Resolución interna",
                "Definición a la que dibuja el motor (16:9). Elegirla aquí evita tener que reiniciar el juego desde su menú.",
                self.settings.resolution,
                &[(1080, "1080p Full HD"), (1440, "1440p 2K"), (2160, "4K UHD")],
                pad_on && self.pad_row == 0,
            ) {
                self.settings.resolution = v;
                changed = true;
            }
            ui.add_space(4.0);

            if let Some(v) = setting_pills(
                ui,
                "Fluidez de imagen",
                "30 FPS conserva la cadencia original de PS4; 60 FPS duplica la respuesta en cámara y combate a velocidad real.",
                self.settings.fps,
                &[(30, "30 FPS · Original"), (60, "60 FPS")],
                pad_on && self.pad_row == 1,
            ) {
                self.settings.fps = v;
                changed = true;
            }
            ui.add_space(4.0);

            if let Some(v) = setting_pills(
                ui,
                "Modo de pantalla",
                "Sin bordes ocupa todo el monitor y permite cambiar de ventana al momento; en Ventana puedes moverla libremente.",
                self.settings.window,
                &[(0, "Sin bordes"), (1, "En ventana")],
                pad_on && self.pad_row == 2,
            ) {
                self.settings.window = v;
                changed = true;
            }
            ui.add_space(4.0);

            if let Some(v) = setting_pills(
                ui,
                "Escalado al adaptar pantalla",
                "Cómo se estira la imagen cuando la resolución interna del juego y el tamaño de tu monitor o ventana son distintos.",
                self.settings.scaling,
                &[(0, "Estándar"), (1, "Nítido")],
                pad_on && self.pad_row == 3,
            ) {
                self.settings.scaling = v;
                changed = true;
            }

            let total_monitors = self.monitors.max(self.settings.monitor);
            if total_monitors > 1 {
                ui.add_space(4.0);
                let labels: Vec<(i32, String)> = (1..=total_monitors)
                    .map(|i| (i, if i == 1 { "1 (Principal)".into() } else { format!("Pantalla {i}") }))
                    .collect();
                let refs: Vec<(i32, &str)> = labels.iter().map(|(i, s)| (*i, s.as_str())).collect();
                if let Some(v) = setting_pills(
                    ui,
                    "Monitor",
                    "Elige en qué pantalla se abre Bloodborne.",
                    self.settings.monitor,
                    &refs,
                    pad_on && self.pad_row == 4,
                ) {
                    self.settings.monitor = v;
                    changed = true;
                }
            }

            if changed {
                self.save_settings();
            }
        }

        fn launcher_image_tab(&mut self, ui: &mut egui::Ui, pad_on: bool) {
            let mut changed = false;
            let preset = self.settings.preset();
            let preset_opts: &[(VisualPreset, &str)] = match preset {
                VisualPreset::Custom => &[
                    (VisualPreset::Original, "Original (PS4)"),
                    (VisualPreset::Enhanced, "Mejorada"),
                    (VisualPreset::Custom, "Personalizada"),
                ],
                _ => &[(VisualPreset::Original, "Original (PS4)"), (VisualPreset::Enhanced, "Mejorada")],
            };
            if let Some(p) = setting_pills(
                ui,
                "Perfil de calidad visual",
                "Mejorada sube al máximo la nitidez lejana (16x) y el escalado nítido sin reducir los FPS.",
                preset,
                preset_opts,
                pad_on && self.pad_row == 0,
            ) {
                if p != VisualPreset::Custom {
                    self.settings.apply_preset(p);
                    changed = true;
                }
            }
            ui.add_space(3.0);

            let aniso_cur = match self.settings.anisotropy {
                8 => 8,
                16 => 16,
                _ => 0,
            };
            if let Some(v) = setting_pills(
                ui,
                "Nitidez de superficies lejanas",
                "Evita que adoquines, tejados y muros vistos en ángulo se difuminen a media distancia.",
                aniso_cur,
                &[(0, "Original (4x)"), (8, "Alta (8x)"), (16, "Máxima (16x)")],
                pad_on && self.pad_row == 1,
            ) {
                self.settings.anisotropy = v;
                changed = true;
            }
            ui.add_space(3.0);

            if let Some(v) = setting_pills(
                ui,
                "Desenfoque de movimiento",
                "Difumina ligeramente el entorno al girar rápido o esquivar.",
                self.settings.motion_blur,
                &[(true, "Activado"), (false, "Apagado")],
                pad_on && self.pad_row == 2,
            ) {
                self.settings.motion_blur = v;
                changed = true;
            }
            ui.add_space(3.0);

            if let Some(v) = setting_pills(
                ui,
                "Efecto de lente en los bordes",
                "Halo cromático rojizo y azulado propio de Yharnam. Apágalo si prefieres bordes limpios.",
                self.settings.aberration,
                &[(true, "Activado"), (false, "Apagado")],
                pad_on && self.pad_row == 3,
            ) {
                self.settings.aberration = v;
                changed = true;
            }
            ui.add_space(3.0);

            if let Some(v) = setting_pills(
                ui,
                "Iconos del mando",
                "Símbolos de botones en menús. En Automático detecta tu mando al instante.",
                self.settings.buttons,
                &[(Buttons::Auto, "Automático"), (Buttons::Xbox, "Xbox"), (Buttons::Ps4, "PlayStation")],
                pad_on && self.pad_row == 4,
            ) {
                self.settings.buttons = v;
                changed = true;
            }
            ui.add_space(3.0);

            if let Some(v) = setting_pills(
                ui,
                "Contador en pantalla",
                "Muestra los FPS o las métricas técnicas en tiempo real durante la partida.",
                self.settings.overlay,
                &[(0, "Oculto"), (1, "Solo FPS"), (2, "Completo izq."), (3, "Completo der.")],
                pad_on && self.pad_row == 5,
            ) {
                self.settings.overlay = v;
                changed = true;
            }
            ui.add_space(4.0);

            ui.horizontal(|ui| {
                ui.add_space(4.0);
                if ui.checkbox(&mut self.settings.background_sound, "Seguir oyendo el juego en segundo plano (Alt + Tab)").changed() {
                    changed = true;
                }
                ui.add_space(16.0);
                if ui.checkbox(&mut self.settings.updates, "Avisar cuando salga una versión nueva").changed() {
                    changed = true;
                }
            });

            if changed {
                self.save_settings();
            }
        }

        fn launcher_files_tab(&mut self, ui: &mut egui::Ui, ctx: &egui::Context, pad_on: bool) {
            let dir = PathBuf::from(&self.target);

            // 1. Partidas guardadas y copias de seguridad
            let (save_files, save_bytes) = backup::save_stats(&dir);
            egui::Frame::none()
                .fill(SURFACE)
                .stroke(stroke(if pad_on { 1.5 } else { 1.0 }, if pad_on { ACCENT } else { LINE }))
                .rounding(Rounding::same(8.0))
                .inner_margin(egui::Margin::symmetric(14.0, 10.0))
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    ui.horizontal(|ui| {
                        ui.vertical(|ui| {
                            ui.label(strong("Partidas guardadas y respaldos", 14.5));
                            let summary = if save_files > 0 {
                                format!(
                                    "Partida activa ({:.1} MB)  ·  {} {}",
                                    save_bytes as f64 / (1024.0 * 1024.0),
                                    self.backups.len(),
                                    if self.backups.len() == 1 { "copia guardada" } else { "copias guardadas" }
                                )
                            } else {
                                format!("Aún no hay partidas en user\\  ·  {} copias en backups\\", self.backups.len())
                            };
                            ui.label(RichText::new(summary).size(12.5).color(MUTED));
                        });
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            if ghost_button(ui, "Abrir carpeta", INK) {
                                let user_dir = dir.join("user");
                                open_in_shell(if user_dir.exists() { &user_dir } else { &dir });
                            }
                            if !self.backups.is_empty() && ghost_button(ui, "Restaurar…", ACCENT) {
                                self.confirm_restore = self.backups.first().cloned();
                            }
                            if secondary(ui, "Respaldar ahora", 126.0) {
                                match backup::create_backup(&dir) {
                                    Ok(b) => {
                                        self.backups = backup::list_backups(&dir);
                                        self.toast = Some(Toast { text: format!("✔ Copia guardada: {}", b.label), color: OK });
                                    }
                                    Err(e) => self.toast = Some(Toast { text: e, color: WARN }),
                                }
                            }
                        });
                    });

                    if let Some(chosen) = self.confirm_restore.clone() {
                        ui.add_space(8.0);
                        egui::Frame::none()
                            .fill(BG)
                            .stroke(stroke(1.0, WARN.linear_multiply(0.7)))
                            .rounding(Rounding::same(6.0))
                            .inner_margin(egui::Margin::symmetric(12.0, 8.0))
                            .show(ui, |ui| {
                                ui.set_width(ui.available_width());
                                ui.horizontal(|ui| {
                                    ui.label(RichText::new("Elegir copia a restaurar:").family(semi()).size(12.5).color(WARN));
                                    egui::ComboBox::from_id_salt("restore_pick")
                                        .selected_text(&chosen.label)
                                        .width(210.0)
                                        .show_ui(ui, |ui| {
                                            for b in &self.backups {
                                                if ui.selectable_label(b.name == chosen.name, &b.label).clicked() {
                                                    self.confirm_restore = Some(b.clone());
                                                }
                                            }
                                        });
                                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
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
                                    });
                                });
                            });
                    }
                });

            ui.add_space(6.0);

            // 2. Rutas de juego y DLC sin recompilar shaders
            egui::Frame::none()
                .fill(SURFACE)
                .stroke(stroke(1.0, LINE))
                .rounding(Rounding::same(8.0))
                .inner_margin(egui::Margin::symmetric(14.0, 10.0))
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    ui.label(strong("Copia del juego y DLC (sin reinstalar shaders)", 14.5));
                    ui.add_space(4.0);

                    // Fila Juego
                    ui.horizontal(|ui| {
                        let st = self.game_status();
                        let (mark, col) = match &st {
                            Some(s) if s.color == OK => ("✔", OK),
                            Some(s) => ("!", s.color),
                            None => ("○", MUTED),
                        };
                        ui.label(RichText::new(mark).color(col).size(13.5));
                        ui.label(RichText::new("Juego:").family(semi()).size(13.0).color(INK));
                        ui.add(egui::Label::new(RichText::new(if self.game.is_empty() { "Sin configurar" } else { &self.game }).size(12.5).color(MUTED)).truncate());
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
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
                        });
                    });

                    if !self.game_is_109() {
                        ui.add_space(2.0);
                        ui.horizontal(|ui| {
                            let ok = self.patch_check == Some(Eboot::Ok109);
                            ui.label(RichText::new(if ok { "✔" } else { "!" }).color(if ok { OK } else { WARN }).size(13.5));
                            ui.label(RichText::new("Parche 1.09:").family(semi()).size(13.0).color(INK));
                            ui.add(egui::Label::new(RichText::new(if self.patch.is_empty() { "Falta elegir carpeta 1.09" } else { &self.patch }).size(12.5).color(MUTED)).truncate());
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                if ghost_button(ui, "Elegir 1.09…", ACCENT) {
                                    if let Some(p) = pick_folder(&self.patch) {
                                        self.set(Slot::Patch, p);
                                        self.persist_routes("✔ Actualización 1.09 guardada.");
                                    }
                                }
                            });
                        });
                    }

                    ui.add_space(2.0);
                    // Fila DLC
                    ui.horizontal(|ui| {
                        let dlc_st = self.dlc_status();
                        let has_dlc = dlc_st.as_ref().is_some_and(|s| s.color == OK);
                        ui.label(RichText::new(if has_dlc { "✔" } else { "○" }).color(if has_dlc { OK } else { SUBTLE }).size(13.5));
                        ui.label(RichText::new("DLC:").family(semi()).size(13.0).color(INK));
                        let desc = match &dlc_st {
                            Some(s) if s.color == OK => format!("{} ({})", s.text, self.dlc),
                            Some(s) => s.text.clone(),
                            None => "Sin DLC configurados (opcional: carpeta con los .pkg de The Old Hunters)".into(),
                        };
                        ui.add(egui::Label::new(RichText::new(desc).size(12.5).color(if has_dlc { OK } else { MUTED })).truncate());
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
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
                        });
                    });
                });

            ui.add_space(6.0);

            // 3. Mantenimiento y diagnóstico
            egui::Frame::none()
                .fill(SURFACE)
                .stroke(stroke(1.0, LINE))
                .rounding(Rounding::same(8.0))
                .inner_margin(egui::Margin::symmetric(14.0, 10.0))
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    ui.horizontal(|ui| {
                        ui.vertical(|ui| {
                            ui.label(strong("Mantenimiento y diagnóstico", 14.0));
                            ui.add(egui::Label::new(RichText::new(dir.display().to_string()).size(12.0).color(SUBTLE)).truncate());
                        });
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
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
                        });
                    });
                });
        }

        fn launcher_page(&mut self, ui: &mut egui::Ui, ctx: &egui::Context, pad_on: bool) {
            self.launcher_banners(ui, ctx);
            egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| {
                match self.tab {
                    Tab::Display => self.launcher_display_tab(ui, pad_on),
                    Tab::Image => self.launcher_image_tab(ui, pad_on),
                    Tab::Files => self.launcher_files_tab(ui, ctx, pad_on),
                }
            });
        }

        fn launcher_footer(&mut self, ui: &mut egui::Ui, ctx: &egui::Context, pad_on: bool) {
            ui.horizontal(|ui| {
                let hint = if pad_on {
                    "Mando activo  ·  LB/RB: sección  ·  ↑↓←→: cambiar ajuste  ·  Start: jugar"
                } else {
                    "En partida: F1 o Back + Start abre Opciones  ·  Los ajustes se guardan al instante"
                };
                ui.label(RichText::new(hint).size(12.5).color(MUTED));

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
                });
            });
        }

        fn offer_page(&mut self, ui: &mut egui::Ui) {
            ui.add_space(12.0);
            egui::Frame::none()
                .fill(SURFACE)
                .stroke(stroke(1.0, LINE_GOLD))
                .rounding(Rounding::same(10.0))
                .inner_margin(egui::Margin::symmetric(22.0, 20.0))
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    ui.label(display_title("Hay una versión nueva disponible", 24.0));
                    ui.add_space(6.0);
                    ui.label(RichText::new(format!("Versión {VERSION}  →  {}", self.offer)).family(semi()).size(16.5).color(ACCENT));
                    ui.add_space(10.0);
                    ui.add(
                        egui::Label::new(
                            RichText::new(
                                "Se descarga desde GitHub, actualiza Moon Presence y abre Bloodborne automáticamente al terminar. Tus partidas guardadas, respaldos y ajustes no se tocan.",
                            )
                            .size(14.0)
                            .color(MUTED),
                        )
                        .wrap(),
                    );
                });
        }

        fn offer_footer(&mut self, ui: &mut egui::Ui, ctx: &egui::Context, pad_down: u16) {
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let enter = ctx.memory(|m| m.focused().is_none()) && ctx.input(|i| i.key_pressed(egui::Key::Enter));
                if primary(ui, true, "Actualizar y jugar", 174.0) || enter || (pad_down & (XINPUT_A | XINPUT_START) != 0) {
                    self.start_update(Job::Fetch(own_dir()), ctx);
                }
                if secondary(ui, "Jugar sin actualizar", 164.0) && play(&own_dir()).is_ok() {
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
                    Eboot::Ok109 => Status { text: "Bloodborne 1.09 verificado".into(), color: OK },
                    Eboot::OtherVersion(_) => Status { text: "Bloodborne (versión anterior): añade abajo la actualización 1.09".into(), color: WARN },
                    e => Status { text: e.explain(), color: BAD },
                }
            })
        }

        fn patch_status(&self) -> Option<Status> {
            if self.game_is_109() {
                return Some(Status { text: "No hace falta: tu carpeta del juego ya incluye la 1.09".into(), color: SUBTLE });
            }
            let e = self.patch_check.as_ref()?;
            Some(match e {
                Eboot::Ok109 => Status { text: "Actualización 1.09 verificada".into(), color: OK },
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
            let stroke = if filled { OK.linear_multiply(0.42) } else { LINE };
            egui::Frame::none()
                .fill(SURFACE)
                .stroke(Stroke::new(1.0_f32, stroke))
                .rounding(Rounding::same(8.0))
                .inner_margin(egui::Margin::symmetric(14.0, 9.0))
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    ui.horizontal(|ui| {
                        let mark = match &status {
                            Some(s) if s.color == OK => ("✔", OK),
                            Some(s) if s.color == BAD => ("✖", BAD),
                            Some(s) if s.color == WARN => ("!", WARN),
                            _ => ("○", SUBTLE),
                        };
                        ui.add_sized([18.0, 20.0], egui::Label::new(RichText::new(mark.0).size(14.5).color(mark.1)));
                        ui.vertical(|ui| {
                            ui.set_width(ui.available_width() - 102.0);
                            ui.label(strong(title, 14.0).color(if enabled { INK } else { SUBTLE }));
                            if !path.is_empty() && enabled {
                                ui.add(egui::Label::new(RichText::new(path).size(12.0).color(SUBTLE)).truncate());
                            }
                            match &status {
                                Some(s) => {
                                    ui.add(egui::Label::new(RichText::new(&s.text).size(12.5).color(s.color)).wrap());
                                }
                                None => {
                                    ui.add(egui::Label::new(RichText::new(hint).size(12.5).color(MUTED)).wrap());
                                }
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
            egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| {
                self.setup_page_inner(ui);
            });
        }

        fn setup_page_inner(&mut self, ui: &mut egui::Ui) {
            ui.horizontal(|ui| {
                ui.label(RichText::new("Elige tus carpetas o arrástralas directamente a esta ventana.").size(13.0).color(MUTED));
                if let Some((dir, _)) = self.installed.clone() {
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if ghost_button(ui, "Volver al lanzador", ACCENT) {
                            self.load_installed_context(&dir);
                            self.page = Page::Launcher;
                        }
                    });
                }
            });
            ui.add_space(6.0);

            let rows: [(Slot, &str, &str); 3] = [
                (Slot::Game, "1. Juego (CUSA00900)", "La carpeta volcada y descifrada de tu PS4"),
                (Slot::Patch, "2. Actualización 1.09", "Solo necesaria si tu carpeta del juego no es ya la 1.09"),
                (Slot::Dlc, "3. DLC (opcional)", "La carpeta con los .pkg de The Old Hunters y los sombreros"),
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
            // Ajustes iniciales rápidos antes del primer arranque
            egui::Frame::none()
                .fill(SURFACE)
                .stroke(stroke(1.0, LINE))
                .rounding(Rounding::same(8.0))
                .inner_margin(egui::Margin::symmetric(14.0, 9.0))
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    ui.horizontal(|ui| {
                        ui.label(strong("Ajustes iniciales:", 13.5));
                        ui.add_space(6.0);
                        for (res, lbl) in [(1080, "1080p"), (1440, "1440p"), (2160, "4K")] {
                            let active = self.settings.resolution == res;
                            let btn = egui::Button::new(RichText::new(lbl).family(semi()).size(12.0).color(if active { ACCENT } else { MUTED }))
                                .fill(if active { ACCENT_BG } else { BG })
                                .stroke(stroke(1.0, if active { ACCENT } else { LINE }))
                                .rounding(Rounding::same(4.0))
                                .min_size(Vec2::new(54.0, 24.0));
                            if ui.add(btn).on_hover_cursor(egui::CursorIcon::PointingHand).clicked() {
                                self.settings.resolution = res;
                            }
                        }
                        ui.add_space(12.0);
                        for (fps, lbl) in [(30, "30 FPS"), (60, "60 FPS")] {
                            let active = self.settings.fps == fps;
                            let btn = egui::Button::new(RichText::new(lbl).family(semi()).size(12.0).color(if active { ACCENT } else { MUTED }))
                                .fill(if active { ACCENT_BG } else { BG })
                                .stroke(stroke(1.0, if active { ACCENT } else { LINE }))
                                .rounding(Rounding::same(4.0))
                                .min_size(Vec2::new(62.0, 24.0));
                            if ui.add(btn).on_hover_cursor(egui::CursorIcon::PointingHand).clicked() {
                                self.settings.fps = fps;
                            }
                        }
                    });
                });

            ui.add_space(8.0);
            ui.horizontal(|ui| {
                ui.label(strong("Instalar en:", 13.5));
                ui.label(RichText::new("(unos 2 GB; tu copia del juego no se duplica, se lee de su carpeta)").size(12.0).color(SUBTLE));
            });
            ui.allocate_ui_with_layout(egui::vec2(ui.available_width(), 32.0), egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if secondary(ui, "Cambiar…", 88.0) {
                    if let Some(p) = pick_folder(&self.target) {
                        self.target = own_folder(&p);
                    }
                }
                ui.add(egui::TextEdit::singleline(&mut self.target).desired_width(ui.available_width()).margin(egui::vec2(8.0, 5.0)));
            });
            ui.add_space(2.0);
            ui.horizontal(|ui| {
                ui.checkbox(&mut self.desktop, "Accesos directos en el Escritorio (Bloodborne y Moon Presence)");
                ui.add_space(12.0);
                ui.checkbox(&mut self.start_menu, "En el menú Inicio");
            });
        }

        fn setup_footer(&mut self, ui: &mut egui::Ui) {
            ui.horizontal(|ui| {
                let game_usable = self.game_check.as_ref().is_some_and(|g| g.ok() && matches!(g.eboot, Eboot::Ok109 | Eboot::OtherVersion(_)));
                let hint = if self.game.is_empty() {
                    "Falta elegir la carpeta del juego (CUSA00900)"
                } else if !game_usable {
                    "Esa carpeta no sirve: revisa el aviso en rojo"
                } else if !self.game_is_109() && self.patch_check != Some(Eboot::Ok109) {
                    "Falta elegir la carpeta de la actualización 1.09"
                } else if self.target.trim().is_empty() {
                    "Falta la carpeta de destino"
                } else {
                    "Compila los shaders para tu gráfica (unos 2 minutos)"
                };
                ui.label(RichText::new(hint).size(12.5).color(MUTED));
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if primary(ui, self.ready(), "Instalar Moon Presence", 190.0) {
                        self.start_install();
                    }
                });
            });
        }

        fn work_page(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
            let p = self.progress.as_ref().unwrap().lock().unwrap().clone();
            if p.done && p.error.is_none() {
                let dir = self.job.updating().map(Path::to_path_buf).unwrap_or_else(|| PathBuf::from(&self.target));
                self.installed = Some((dir.clone(), VERSION.to_string()));
                self.just_installed = matches!(self.job, Job::Install);
                if !self.just_installed {
                    self.toast = Some(Toast { text: format!("✔ {APP} está al día (v{VERSION})."), color: OK });
                }
                self.enter_launcher(&dir, ctx);
                return;
            }
            let failed = p.done && p.error.is_some();
            let (title, text) = match (self.job.updating().is_some(), failed) {
                (false, false) => ("Instalando Moon Presence", "Empaqueta el código del juego y compila sus shaders para tu tarjeta gráfica."),
                (false, true) => ("No se pudo completar la instalación", "Nada de tu copia original del juego se ha modificado. Puedes volver y reintentarlo."),
                (true, false) => ("Actualizando Moon Presence", "Tus partidas guardadas, respaldos y ajustes permanecen intactos."),
                (true, true) => ("No se pudo completar la actualización", "Tus partidas y la versión anterior siguen intactas."),
            };
            ui.add_space(6.0);
            ui.label(display_title(title, 23.0));
            ui.label(RichText::new(text).size(13.5).color(MUTED));
            ui.add_space(20.0);
            ui.horizontal(|ui| {
                ui.label(strong(&p.step, 14.0));
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    ui.label(RichText::new(format!("{:.0} %", p.fraction * 100.0)).family(semi()).size(14.0).color(ACCENT));
                });
            });
            ui.add_space(5.0);
            let (rect, _) = ui.allocate_exact_size(egui::vec2(ui.available_width(), 9.0), egui::Sense::hover());
            ui.painter().rect_filled(rect, Rounding::same(4.5), SURFACE_HI);
            let mut bar = rect;
            bar.set_width(rect.width() * p.fraction.clamp(0.0, 1.0));
            ui.painter().rect_filled(bar, Rounding::same(4.5), if failed { BAD } else { ACCENT });
            if let Some(e) = &p.error {
                ui.add_space(12.0);
                egui::Frame::none()
                    .fill(CRIMSON.linear_multiply(0.22))
                    .stroke(stroke(1.0, BAD.linear_multiply(0.5)))
                    .rounding(Rounding::same(8.0))
                    .inner_margin(egui::Margin::same(12.0))
                    .show(ui, |ui| {
                        ui.set_width(ui.available_width());
                        ui.add(egui::Label::new(RichText::new(e).size(13.0).color(BAD)).wrap());
                    });
            }
            ui.add_space(14.0);
            let open = failed || self.details;
            if ui
                .add(egui::Label::new(RichText::new(if open { "▾ Ocultar registro detallado" } else { "▸ Ver registro detallado" }).size(12.5).color(MUTED)).sense(egui::Sense::click()))
                .on_hover_cursor(egui::CursorIcon::PointingHand)
                .clicked()
            {
                self.details = !self.details;
            }
            if open {
                ui.add_space(4.0);
                egui::Frame::none()
                    .fill(SURFACE)
                    .stroke(stroke(1.0, LINE))
                    .rounding(Rounding::same(8.0))
                    .inner_margin(egui::Margin::same(12.0))
                    .show(ui, |ui| {
                        ui.set_width(ui.available_width());
                        egui::ScrollArea::vertical().max_height(185.0).stick_to_bottom(true).show(ui, |ui| {
                            for l in &p.log {
                                ui.label(RichText::new(l).size(12.0).color(MUTED).monospace());
                            }
                        });
                    });
            }
            if !p.done {
                ctx.request_repaint_after(std::time::Duration::from_millis(100));
            }
        }

        fn work_footer(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
            let failed = self.progress.as_ref().is_some_and(|p| {
                let g = p.lock().unwrap();
                g.done && g.error.is_some()
            });
            ui.horizontal(|ui| {
                let hint = match &self.job {
                    _ if failed => "",
                    Job::Install | Job::Apply { reopen: false, .. } => "Puedes dejar esta ventana en segundo plano mientras termina.",
                    _ => "Bloodborne se abrirá automáticamente en cuanto termine.",
                };
                ui.label(RichText::new(hint).size(12.5).color(MUTED));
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
                    } else if secondary(ui, "Volver", 104.0) {
                        self.page = Page::Setup;
                    }
                });
            });
        }

        fn uninstall_page(&mut self, ui: &mut egui::Ui) {
            let u = self.uninstall.as_mut().unwrap();
            let line = |ui: &mut egui::Ui, text: String, color: Color32| {
                ui.add(egui::Label::new(RichText::new(text).size(13.5).color(color)).wrap());
            };
            ui.add_space(6.0);
            match &u.result {
                None => {
                    ui.label(display_title(format!("Desinstalar {APP}"), 23.0));
                    ui.add_space(4.0);
                    line(ui, format!("Se eliminarán los ejecutables, shaders y accesos directos de {}. Tu copia original de Bloodborne y tus DLC no se tocan.", u.dir.display()), MUTED);
                    ui.add_space(16.0);
                    egui::Frame::none()
                        .fill(SURFACE)
                        .stroke(stroke(1.0, if u.keep { LINE } else { WARN }))
                        .rounding(Rounding::same(8.0))
                        .inner_margin(egui::Margin::symmetric(14.0, 12.0))
                        .show(ui, |ui| {
                            ui.set_width(ui.available_width());
                            ui.checkbox(&mut u.keep, "Conservar mis partidas guardadas, respaldos y ajustes");
                            if !u.keep {
                                ui.add_space(4.0);
                                line(ui, "Atención: tus partidas (user\\) y copias de seguridad (backups\\) se borrarán para siempre.".into(), WARN);
                            }
                        });
                }
                Some(Ok(r)) => {
                    ui.label(display_title("Moon Presence se ha desinstalado", 23.0));
                    ui.add_space(6.0);
                    if u.keep {
                        line(ui, format!("Tus partidas, respaldos y ajustes siguen a salvo en {}. Si vuelves a instalar ahí, los recuperarás al instante.", u.dir.display()), MUTED);
                    }
                    let other: Vec<&str> = r
                        .left
                        .iter()
                        .map(String::as_str)
                        .filter(|n| !(u.keep && uninstall::KEPT.contains(n)))
                        .collect();
                    if !other.is_empty() {
                        ui.add_space(12.0);
                        line(ui, format!("En la carpeta solo queda lo que no creó el instalador: {}", other.join(", ")), MUTED);
                    }
                }
                Some(Err(failed)) => {
                    ui.label(display_title("No se pudo completar la desinstalación", 23.0));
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
                if primary(ui, true, if u.result.is_some() { "Reintentar" } else { "Desinstalar" }, 144.0) {
                    u.run();
                }
                back = secondary(ui, "Cancelar", 104.0);
            });
            if back {
                self.uninstall = None;
                if self.installed.is_none() {
                    ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                }
            }
        }

        fn dropped(&mut self, ctx: &egui::Context) {
            let files: Vec<PathBuf> = ctx.input(|i| i.raw.dropped_files.iter().filter_map(|f| f.path.clone()).collect());
            if self.page != Page::Setup || self.uninstall.is_some() {
                return;
            }
            for f in files {
                match classify(&f, !self.game.is_empty()) {
                    Some((slot, dir)) => self.set(slot, dir.display().to_string()),
                    None => self.notice = Some(format!("{}: no es una carpeta de Bloodborne, actualización 1.09 ni DLC (.pkg)", f.display())),
                }
            }
        }
    }

    impl eframe::App for App {
        fn update(&mut self, ctx: &egui::Context, _: &mut eframe::Frame) {
            self.dropped(ctx);

            let snap = *self.pad_state.lock().unwrap();
            let pad_down = snap.buttons & !self.prev_pad_buttons;
            self.prev_pad_buttons = snap.buttons;

            if self.page == Page::Launcher && self.uninstall.is_none() {
                self.handle_launcher_gamepad(ctx, pad_down);
                if ctx.input(|i| i.modifiers.ctrl && i.key_pressed(egui::Key::Tab)) {
                    let delta = if ctx.input(|i| i.modifiers.shift) { -1 } else { 1 };
                    self.tab = self.tab.shift(delta);
                    self.pad_row = 0;
                }
            }

            let hero_frame = egui::Frame::none().fill(SURFACE).inner_margin(egui::Margin::ZERO);
            egui::TopBottomPanel::top("hero").frame(hero_frame).show(ctx, |ui| {
                self.draw_hero(ui, ctx, snap.connected);
            });

            let footer = egui::Frame::none()
                .fill(SURFACE)
                .inner_margin(egui::Margin::symmetric(28.0, 12.0))
                .stroke(Stroke::new(1.0_f32, LINE));
            egui::TopBottomPanel::bottom("footer").frame(footer).show(ctx, |ui| {
                if self.uninstall.is_some() {
                    return self.uninstall_footer(ui, ctx);
                }
                match self.page {
                    Page::Setup => self.setup_footer(ui),
                    Page::Launcher => self.launcher_footer(ui, ctx, snap.connected),
                    Page::Offer => self.offer_footer(ui, ctx, pad_down),
                    Page::Work => self.work_footer(ui, ctx),
                }
            });

            let body = egui::Frame::none()
                .fill(BG)
                .inner_margin(egui::Margin { left: 28.0, right: 28.0, top: 14.0, bottom: 12.0 });
            egui::CentralPanel::default().frame(body).show(ctx, |ui| {
                if self.uninstall.is_some() {
                    return self.uninstall_page(ui);
                }
                match self.page {
                    Page::Setup => self.setup_page(ui),
                    Page::Launcher => self.launcher_page(ui, ctx, snap.connected),
                    Page::Offer => self.offer_page(ui),
                    Page::Work => self.work_page(ui, ctx),
                }
            });

            if self.page == Page::Setup && self.uninstall.is_none() && ctx.input(|i| !i.raw.hovered_files.is_empty()) {
                let screen = ctx.screen_rect();
                let painter = ctx.layer_painter(egui::LayerId::new(egui::Order::Foreground, egui::Id::new("drop")));
                painter.rect_filled(screen, Rounding::ZERO, Color32::from_black_alpha(210));
                painter.rect_stroke(screen.shrink(14.0), Rounding::same(10.0), Stroke::new(2.0_f32, ACCENT));
                painter.text(
                    screen.center(),
                    egui::Align2::CENTER_CENTER,
                    "Suelta la carpeta del juego (CUSA00900), actualización 1.09 o DLC (.pkg)",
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

    /// Detecta la instalación: primero si este propio Setup.exe vive en una carpeta instalada, o por el registro (nuevo o legado).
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

    /// Abre Bloodborne. Pone MP_NO_OFFER y THD_NO_OFFER para que bbnative.exe no vuelva a sacar --offer.
    fn play(dir: &Path) -> Result<(), String> {
        std::process::Command::new(dir.join("bbnative.exe"))
            .env("MP_NO_OFFER", "1")
            .env("THD_NO_OFFER", "1")
            .current_dir(dir)
            .spawn()
            .map(|_| ())
            .map_err(|e| format!("no se puede abrir Bloodborne: {e}"))
    }

    fn fetch(dir: &Path, p: &Shared) -> Result<bool, String> {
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
        let data = if let Ok(local) = local_override {
            say(format!("Copiando {local}"), 0.5);
            std::fs::read(&local).map_err(|e| format!("{local}: {e}"))?
        } else {
            say("Buscando la última versión en GitHub".into(), 0.0);
            let r = update::latest()?;
            if !update::newer(&r.version, VERSION) {
                say(format!("Ya tienes la última versión ({VERSION})"), 1.0);
                update::wait_free(&[dir.join("bbnative.exe")], std::time::Duration::from_secs(60))?;
                return play(dir).map(|_| true);
            }
            say(format!("Descargando Moon Presence {}", r.version), 0.05);
            let data = update::get(&r.url, r.size, &mut |n| p.lock().unwrap().fraction = 0.05 + 0.9 * n as f32 / r.size.max(1) as f32)?;
            update::verify(&data, &r)?;
            data
        };
        let new = dir.join("update");
        let _ = std::fs::remove_dir_all(&new);
        std::fs::create_dir_all(&new).map_err(|e| e.to_string())?;
        std::fs::write(new.join("Setup.exe"), &data).map_err(|e| format!("Setup.exe: {e}"))?;
        say("Aplicando la versión nueva".into(), 1.0);
        std::process::Command::new(new.join("Setup.exe"))
            .arg("--apply")
            .arg(dir)
            .spawn()
            .map_err(|e| format!("Windows no deja abrir el actualizador: {e}"))?;
        Ok(true)
    }

    fn apply(dir: &Path, p: &Shared) -> Result<(), String> {
        p.lock().unwrap().step = "Esperando a que se cierre el juego".into();
        let me = std::env::current_exe().unwrap_or_default();
        let target_setup = dir.join("Setup.exe");
        let is_self = matches!((std::fs::canonicalize(&me), std::fs::canonicalize(&target_setup)), (Ok(a), Ok(b)) if a == b);
        let mut locked = vec![dir.join("bbnative.exe"), dir.join("bbfxc.exe")];
        if !is_self {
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
            std::fs::copy(&me, at("Setup.exe")).map_err(|e| format!("Setup.exe: {e}"))?;
        }
        icons(plan);
        Ok(())
    }

    /// Repone o migra los accesos directos («The Hunter's Dream.lnk» -> «Bloodborne.lnk» + «Moon Presence.lnk»)
    /// y actualiza la entrada en «Aplicaciones instaladas» al nuevo nombre.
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

    /// Genera game.ico (desde sce_sys/icon0.png de la copia del jugador) para «Bloodborne» y launcher.ico (propio) para «Moon Presence».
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

    /// Crea los dos accesos pedidos (#130): «Bloodborne» (directo al juego) y «Moon Presence» (el lanzador).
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

    /// Accesos dentro de la propia carpeta instalada: «Moon Presence» y «Uninstall».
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

    fn shortcuts(plan: &Plan, p: &Shared) -> Result<(), String> {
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
        if args == ["--uninstall", "--quiet"] {
            let mut u = Uninstall::new(own_dir());
            u.run();
            erase_me();
            std::process::exit(!matches!(u.result, Some(Ok(_))) as i32)
        }
        let options = eframe::NativeOptions {
            viewport: egui::ViewportBuilder::default()
                .with_title(format!("{APP} {VERSION}"))
                .with_inner_size([860.0, 640.0])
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
