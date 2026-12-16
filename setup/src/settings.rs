//! Ajustes del jugador (settings.ini), con el mismo formato que lee y escribe host/src/menu.cpp.

use std::fs;
use std::path::Path;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Buttons {
    Auto,
    Xbox,
    Ps4,
}

impl Buttons {
    pub fn as_str(self) -> &'static str {
        match self {
            Buttons::Auto => "auto",
            Buttons::Xbox => "xbox",
            Buttons::Ps4 => "ps4",
        }
    }

    pub fn parse(s: &str) -> Option<Self> {
        if s.eq_ignore_ascii_case("auto") {
            Some(Buttons::Auto)
        } else if s.eq_ignore_ascii_case("xbox") {
            Some(Buttons::Xbox)
        } else if s.eq_ignore_ascii_case("ps4") {
            Some(Buttons::Ps4)
        } else {
            None
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum VisualPreset {
    Original,
    Enhanced,
    Custom,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Settings {
    pub window: i32,
    pub monitor: i32,
    pub fps: i32,
    pub anisotropy: i32,
    pub motion_blur: bool,
    pub aberration: bool,
    pub background_sound: bool,
    pub resolution: i32,
    pub scaling: i32,
    pub buttons: Buttons,
    pub overlay: i32,
    pub updates: bool,
    pub detail: i32,
    pub skip_logos: bool,
}

impl Default for Settings {
    fn default() -> Self {
        Self {
            window: 0,
            monitor: 1,
            fps: 30,
            anisotropy: 0,
            motion_blur: true,
            aberration: true,
            background_sound: true,
            resolution: 1080,
            scaling: 0,
            buttons: Buttons::Auto,
            overlay: 0,
            updates: true,
            detail: 1,
            skip_logos: false,
        }
    }
}

impl Settings {
    pub fn load(path: &Path) -> Self {
        let Ok(text) = fs::read_to_string(path) else {
            return Self::default();
        };
        Self::from_ini(&text)
    }

    pub fn from_ini(text: &str) -> Self {
        let mut s = Self::default();
        let mut detail = None;
        for raw in text.lines() {
            let line = raw.split('#').next().unwrap_or("").trim();
            let Some((k, v)) = line.split_once('=') else { continue };
            let (key, val) = (k.trim(), v.trim());
            let num = val.parse::<i32>().ok();
            match key {
                "window" if matches!(num, Some(0 | 1)) => s.window = num.unwrap(),
                "monitor" if matches!(num, Some(1..=16)) => s.monitor = num.unwrap(),
                "fps" if matches!(num, Some(30 | 60)) => s.fps = num.unwrap(),
                "anisotropy" if matches!(num, Some(0 | 2 | 4 | 8 | 16)) => s.anisotropy = num.unwrap(),
                "motion_blur" if matches!(num, Some(0 | 1)) => s.motion_blur = num == Some(1),
                "aberration" if matches!(num, Some(0 | 1)) => s.aberration = num == Some(1),
                "background_sound" if matches!(num, Some(0 | 1)) => s.background_sound = num == Some(1),
                "resolution" if matches!(num, Some(1080 | 1440 | 2160)) => s.resolution = num.unwrap(),
                "scaling" if matches!(num, Some(0 | 1)) => s.scaling = num.unwrap(),
                "buttons" => {
                    if let Some(b) = Buttons::parse(val) {
                        s.buttons = b;
                    } else if let Some(n @ 0..=2) = num {
                        s.buttons = [Buttons::Auto, Buttons::Xbox, Buttons::Ps4][n as usize];
                    }
                }
                "overlay" if matches!(num, Some(0..=3)) => s.overlay = num.unwrap(),
                "updates" if matches!(num, Some(0 | 1)) => s.updates = num == Some(1),
                "detail" if matches!(num, Some(1 | 2 | 4 | 8)) => detail = num,
                "skip_logos" if matches!(num, Some(0 | 1)) => s.skip_logos = num == Some(1),
                _ => {}
            }
        }
        // Un archivo de antes de esta opción (#143): quien tiene el filtro al máximo quiere también el detalle. Igual en menu.cpp.
        s.detail = detail.unwrap_or(if s.anisotropy == 16 { 8 } else { 1 });
        s
    }

    pub fn to_ini(&self) -> String {
        let b = |v: bool| if v { 1 } else { 0 };
        format!(
            "# Ajustes de Moon Presence. Se cambian en el lanzador o en el juego: Back + Start en el mando, o F1.\n\
             window = {}    # 0: pantalla completa sin bordes; 1: en ventana\n\
             monitor = {}    # 1: la principal; 2…: las demás, de izquierda a derecha\n\
             fps = {}    # 30 o 60\n\
             anisotropy = {}    # nitidez de superficies lejanas: 0, original (4x); 8 o 16\n\
             motion_blur = {}    # desenfoque al girar la cámara: 1 o 0\n\
             aberration = {}    # efecto de lente en los bordes: 1 o 0\n\
             background_sound = {}    # sonido en segundo plano: 1 o 0\n\
             resolution = {}    # alto de la imagen del juego, en 16:9: 1080, 1440 o 2160; en el menú, solo desde el principal, y reinicia el juego\n\
             scaling = {}    # ajuste al estirar la ventana: 0, estándar de Windows; 1, nítido del port\n\
             buttons = {}    # iconos de botones: auto (según el mando), xbox o ps4\n\
             overlay = {}    # panel de depuración: 0, oculto; 1, solo FPS; 2, completo (izquierda); 3, completo (derecha)\n\
             updates = {}    # avisar en el menú principal si hay una versión nueva: 1 o 0\n\
             detail = {}    # detalle a distancia: 1, original; 4 u 8, los modelos y las texturas cambian ese número de veces más lejos\n\
             skip_logos = {}    # sin los logos del arranque: 1 o 0\n",
            self.window,
            self.monitor,
            self.fps,
            self.anisotropy,
            b(self.motion_blur),
            b(self.aberration),
            b(self.background_sound),
            self.resolution,
            self.scaling,
            self.buttons.as_str(),
            self.overlay,
            b(self.updates),
            self.detail,
            b(self.skip_logos),
        )
    }

    pub fn save(&self, path: &Path) -> Result<(), String> {
        if let Some(parent) = path.parent() {
            fs::create_dir_all(parent).map_err(|e| e.to_string())?;
        }
        let tmp = path.with_extension("ini.new");
        fs::write(&tmp, self.to_ini()).map_err(|e| format!("{}: {e}", path.display()))?;
        fs::rename(&tmp, path).map_err(|e| {
            let _ = fs::remove_file(&tmp);
            format!("{}: {e}", path.display())
        })
    }

    /// Coincide con kOriginal y kHigh de host/src/menu.cpp.
    pub fn preset(&self) -> VisualPreset {
        if self.fps == 30 && self.anisotropy == 0 && self.motion_blur && self.aberration && self.resolution == 1080 && self.scaling == 0 && self.detail == 1 {
            VisualPreset::Original
        } else if self.anisotropy == 16 && self.scaling == 1 && self.detail == 8 {
            VisualPreset::Enhanced
        } else {
            VisualPreset::Custom
        }
    }

    pub fn apply_preset(&mut self, preset: VisualPreset) {
        match preset {
            VisualPreset::Original => {
                self.fps = 30;
                self.anisotropy = 0;
                self.motion_blur = true;
                self.aberration = true;
                self.resolution = 1080;
                self.scaling = 0;
                self.detail = 1;
            }
            VisualPreset::Enhanced => {
                self.anisotropy = 16;
                self.scaling = 1;
                self.detail = 8;
            }
            VisualPreset::Custom => {}
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn round_trip_and_host_format() {
        let mut s = Settings::default();
        assert_eq!(s.preset(), VisualPreset::Original);
        s.fps = 60;
        s.resolution = 1440;
        s.apply_preset(VisualPreset::Enhanced);
        s.buttons = Buttons::Ps4;
        s.motion_blur = false;
        s.overlay = 1;
        s.skip_logos = true;
        assert_eq!(s.preset(), VisualPreset::Enhanced);

        let dir = std::env::temp_dir().join(format!("mp-settings-{}", std::process::id()));
        let path = dir.join("settings.ini");
        s.save(&path).unwrap();
        let loaded = Settings::load(&path);
        assert_eq!(loaded, s);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn ignores_invalid_values() {
        let raw = "fps = 144\nresolution = 720\nbuttons = switch\nanisotropy = 16\nmotion_blur = 0\n";
        let s = Settings::from_ini(raw);
        assert_eq!(s.fps, 30);
        assert_eq!(s.resolution, 1080);
        assert_eq!(s.buttons, Buttons::Auto);
        assert_eq!(s.anisotropy, 16);
        assert!(!s.motion_blur);
    }

    #[test]
    fn detail_in_files_from_before() {
        assert_eq!(Settings::from_ini("anisotropy = 16\n").detail, 8);
        assert_eq!(Settings::from_ini("anisotropy = 8\n").detail, 1);
        assert_eq!(Settings::from_ini("detail = 1\nanisotropy = 16\n").detail, 1);
        assert_eq!(Settings::from_ini("detail = 3\n").detail, 1);
    }

    /// El menú del juego (F1) y el lanzador llaman igual a cada ajuste y a cada opción (#130): quien cambie uno, cambia el otro.
    #[test]
    fn same_names_as_the_game_menu() {
        let (game, launcher) = (include_str!("../../host/src/menu.cpp"), include_str!("main.rs"));
        for name in [
            "Resolución", "1920×1080", "2560×1440", "3840×2160", "FPS", "30 FPS", "60 FPS", "Modo de pantalla", "Sin bordes", "Ventana",
            "Escalado", "Estándar", "Nítido", "Calidad", "Original (PS4)", "Alta", "Personalizada", "Detalle a distancia", "Original", "Alto", "Máximo", "Saltar los logos del inicio", "Filtro anisotrópico", "4x", "8x", "16x",
            "Desenfoque de movimiento", "Activado", "Desactivado", "Aberración cromática", "Activada", "Desactivada", "Iconos del mando",
            "Automático", "Xbox", "PlayStation", "Monitor", "Sonido en segundo plano", "Buscar actualizaciones al iniciar",
        ] {
            assert!(game.contains(&format!("L\"{name}\"")), "el menú del juego no dice «{name}»");
            assert!(launcher.contains(&format!("\"{name}\"")), "el lanzador no dice «{name}»");
        }
    }
}
