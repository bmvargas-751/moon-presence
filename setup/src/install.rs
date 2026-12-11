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
}

pub type Shared = Arc<Mutex<Progress>>;

fn say(p: &Shared, step: &str, fraction: f32) {
    let mut g = p.lock().unwrap();
    g.step = step.to_string();
    g.fraction = fraction;
    g.log.push(step.to_string());
}

/// thd.ini: las rutas que lee bbnative.exe al abrirse sin opciones (host/src/main.cpp, installed_args).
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
    fs::write(plan.target.join("thd.ini"), ini(plan)).map_err(|e| e.to_string())?;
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

/// Borra lo instalado. Las partidas (user/) solo si `saves` es true.
pub fn remove(target: &Path, saves: bool) -> Vec<String> {
    let mut failed = Vec::new();
    for name in ["modules", "out", "bbnative.exe", "bbfxc.exe", "thd.ini", "settings.ini", "thd.ico", "shaders-work"] {
        let p = target.join(name);
        let r = if p.is_dir() { fs::remove_dir_all(&p) } else if p.exists() { fs::remove_file(&p) } else { Ok(()) };
        if let Err(e) = r {
            failed.push(format!("{}: {e}", p.display()));
        }
    }
    if saves {
        let _ = fs::remove_dir_all(target.join("user"));
    }
    failed
}
