//! Lo que hace Setup.exe al pulsar «Instalar»: cada paso informa de su avance y, si falla, dice por qué.

use crate::check;
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};

/// Lo que se instala, tal como lo eligió el jugador.
#[derive(Clone, Debug, Default)]
pub struct Plan {
    pub game: PathBuf,
    pub patch: Option<PathBuf>,
    pub dlc: Option<PathBuf>,
    pub target: PathBuf,
    pub desktop: bool,
    pub start_menu: bool,
}

/// Avance que lee la ventana.
#[derive(Clone, Debug, Default)]
pub struct Progress {
    pub step: String,
    pub fraction: f32,
    pub log: Vec<String>,
    pub done: bool,
    pub error: Option<String>,
    /// Lo que dejó instalado una actualización; None, nada nuevo.
    pub version: Option<String>,
}

pub type Shared = Arc<Mutex<Progress>>;

fn say(p: &Shared, step: &str, fraction: f32) {
    let mut g = p.lock().unwrap();
    g.step = step.to_string();
    g.fraction = fraction;
    g.log.push(step.to_string());
}

/// Archivo de rutas que lee bbnative.exe al abrirse sin opciones (host/src/main.cpp, installed_args).
/// Se mantiene compatibilidad de lectura y actualización con thd.ini de instalaciones anteriores (#130).
pub const INI: &str = "moon-presence.ini";
pub const LEGACY_INI: &str = "thd.ini";

pub fn ini_path(dir: &Path) -> Option<PathBuf> {
    for name in [INI, LEGACY_INI] {
        let p = dir.join(name);
        if p.is_file() {
            return Some(p);
        }
    }
    None
}

pub fn is_installed(dir: &Path) -> bool {
    ini_path(dir).is_some()
}

pub fn ini(plan: &Plan) -> String {
    let mut s = format!("game={}\n", plan.game.display());
    if let Some(p) = &plan.patch {
        s += &format!("patch={}\n", p.display());
    }
    if let Some(d) = &plan.dlc {
        s += &format!("dlc={}\n", d.display());
    }
    s
}

pub fn write_ini(dir: &Path, plan: &Plan) -> Result<(), String> {
    let body = ini(plan);
    fs::write(dir.join(INI), &body).map_err(|e| format!("{INI}: {e}"))?;
    if dir.join(LEGACY_INI).is_file() {
        let _ = fs::write(dir.join(LEGACY_INI), &body);
    }
    Ok(())
}

/// El eboot.bin con el que se juega: el de la actualización si la hay; si no, el del juego.
pub fn eboot_of(plan: &Plan) -> PathBuf {
    match &plan.patch {
        Some(p) if p.join("eboot.bin").exists() => p.join("eboot.bin"),
        _ => plan.game.join("eboot.bin"),
    }
}

/// El archivo del juego con la actualización por delante, como lo ve el host (--patch).
pub fn game_file(plan: &Plan, rel: &str) -> PathBuf {
    if let Some(p) = &plan.patch {
        if p.join(rel).exists() {
            return p.join(rel);
        }
    }
    plan.game.join(rel)
}

/// Los pasos que no dependen de Windows: comprobar y empaquetar. Los de Windows (copiar el programa, shaders,
/// accesos directos y desinstalación) se pasan en `extra`, cada uno con su nombre y su peso en la barra.
pub fn run(plan: &Plan, p: &Shared, extra: &[(&str, f32, &dyn Fn(&Plan, &Shared) -> Result<(), String>)]) -> Result<(), String> {
    say(p, "Comprobando el juego", 0.0);
    let e = check::check_eboot(&eboot_of(plan));
    if e != check::Eboot::Ok109 {
        return Err(e.explain());
    }
    fs::create_dir_all(plan.target.join("modules")).map_err(|e| format!("no se puede crear la carpeta de instalación: {e}"))?;
    fs::create_dir_all(plan.target.join("user")).map_err(|e| e.to_string())?;
    let mods = [("eboot.bin", "eboot"), ("sce_module/libc.prx", "libc"), ("sce_module/libSceFios2.prx", "libSceFios2")];
    for (i, (rel, name)) in mods.iter().enumerate() {
        say(p, &format!("Empaquetando el código del juego ({name})"), 0.02 + 0.08 * i as f32 / 3.0);
        let data = fs::read(game_file(plan, rel)).map_err(|e| format!("{rel}: {e}"))?;
        let (body, _) = crate::pack::pack(&data).map_err(|e| format!("{rel}: {e}"))?;
        fs::write(plan.target.join("modules").join(format!("{name}.bbm")), body).map_err(|e| e.to_string())?;
    }
    write_ini(&plan.target, plan)?;
    let total: f32 = extra.iter().map(|x| x.1).sum::<f32>().max(1e-6);
    let mut at = 0.1;
    for (name, weight, step) in extra {
        say(p, name, at);
        step(plan, p)?;
        at += 0.9 * weight / total;
    }
    say(p, "Listo", 1.0);
    Ok(())
}

/// Compila una carpeta de HLSL (list.tsv) a un .pak: en Windows, bbfxc.exe. Recibe el avance de 0 a 1.
pub type Compile<'a> = &'a dyn Fn(&Path, &Path, &mut dyn FnMut(f32)) -> Result<String, String>;

/// Los shaders del juego, para la tarjeta gráfica del jugador: se traducen (tools/shaders, en Rust) y se compilan.
/// shaders.pak (los del juego), eboot.pak (Scaleform y CoreGraphics2) y yebis-only.pak (posproceso, solo de BB).
pub fn shaders(plan: &Plan, p: &Shared, compile: Compile) -> Result<(), String> {
    use crate::shader;
    let (base, span) = (p.lock().unwrap().fraction, 0.8f32);
    let set = |x: f32, step: Option<String>| {
        let mut g = p.lock().unwrap();
        g.fraction = base + span * x;
        if let Some(s) = step {
            g.step = s.clone();
            g.log.push(s);
        }
    };
    let work = plan.target.join("shaders-work");
    let file = fs::read(eboot_of(plan)).map_err(|e| format!("eboot.bin: {e}"))?;
    let elf = check::unself(&file).map_err(|e| e.explain())?;
    let mut dirs = Vec::new();
    if let Some(patch) = &plan.patch {
        dirs.push(patch.join("dvdroot_ps4/shader"));
    }
    dirs.push(plan.game.join("dvdroot_ps4/shader"));
    let groups: [(&str, &str, Vec<(String, Vec<u8>)>, bool); 3] = [
        ("game", "shaders.pak", shader::game_shaders(&dirs)?, false),
        ("eboot", "eboot.pak", shader::embedded(&elf), false),
        ("yebis", "yebis-only.pak", shader::yebis_archive(&elf)?.into_iter().collect(), true),
    ];
    set(0.0, Some("Traduciendo los shaders del juego".into()));
    let total: usize = groups.iter().map(|g| g.2.len()).sum();
    let mut done = 0;
    for (name, _, items, yebis) in &groups {
        let (good, bad) = shader::translate_all(items, &work.join(name), *yebis, &mut |n, _| set(0.1 * (done + n) as f32 / total as f32, None))?;
        done += items.len();
        p.lock().unwrap().log.push(format!("  {name}: {good} traducidos{}", if bad.is_empty() { String::new() } else { format!(", {} sin traducir", bad.len()) }));
    }
    let mut at = 0.1;
    for (name, pak, items, _) in &groups {
        let w = 0.9 * items.len() as f32 / total as f32;
        set(at, Some(format!("Compilando los shaders para tu tarjeta gráfica ({name})")));
        let msg = compile(&work.join(name), &plan.target.join("modules").join(pak), &mut |x| set(at + w * x.clamp(0.0, 1.0), None))?;
        p.lock().unwrap().log.push(format!("  {msg}"));
        at += w;
    }
    let _ = fs::remove_dir_all(&work);
    crate::update::mark_shaders(&plan.target)
}
