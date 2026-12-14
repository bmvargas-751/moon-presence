//! Desinstalar (#124): quita lo que puso Setup.exe y nada más. Las partidas y los ajustes, solo si se pide.

use std::fs;
use std::path::{Path, PathBuf};

/// El acceso directo de la carpeta del juego que abre «Setup.exe --uninstall» (#126).
pub const LINK: &str = "Uninstall.lnk";

/// Lo que ponen en la carpeta el instalador y el juego. Faltan aquí, porque van aparte: user\ y settings.ini (del jugador),
/// Setup.exe (puede ser este programa) y thd.ini, que se borra el último: mientras esté, se puede repetir.
const OURS: [&str; 12] = ["modules", "out", "update", "shaders-work", "bbnative.exe", "bbnative.prev.exe", "bbnative.new", "bbfxc.exe", "thd.ico", "install.log", "shortcuts.txt", LINK];

/// Lo que hay que saber al acabar: si falta borrar este mismo programa (erase_later), y qué queda en la carpeta.
#[derive(Debug, PartialEq)]
pub struct Removed { pub me_left: bool, pub left: Vec<String> }

fn same(a: &Path, b: &Path) -> bool {
    matches!((fs::canonicalize(a), fs::canonicalize(b)), (Ok(a), Ok(b)) if a == b)
}

/// Desinstala `dir`; `me` es el programa que lo pide. Si algo falla, dice qué, y lo instalado sigue registrado para repetirlo.
pub fn remove(dir: &Path, me: &Path, keep: bool, unregister: &dyn Fn(&Path) -> Result<(), String>) -> Result<Removed, Vec<String>> {
    if !dir.join("thd.ini").is_file() {
        return Err(vec![format!("en {} no hay nada instalado", dir.display())]);
    }
    crate::update::wait_free(&[dir.join("bbnative.exe")], std::time::Duration::ZERO).map_err(|e| vec![e])?;
    let shortcuts = fs::read_to_string(dir.join("shortcuts.txt")).unwrap_or_default();
    let mut failed = Vec::new();
    let mut erase = |p: PathBuf| {
        let r = match fs::symlink_metadata(&p) {
            Ok(m) if m.is_dir() => fs::remove_dir_all(&p),
            Ok(_) => fs::remove_file(&p),
            Err(_) => Ok(()),
        };
        if let Err(e) = r { failed.push(format!("{}: {e}", p.display())); }
    };
    for l in shortcuts.lines().filter(|l| l.to_lowercase().ends_with(".lnk")) { erase(l.into()); }
    for name in OURS { erase(dir.join(name)); }
    if !keep {
        for name in ["user", "settings.ini"] { erase(dir.join(name)); }
    }
    let setup = dir.join("Setup.exe");
    let me_left = same(&setup, me);
    if !me_left { erase(setup); }
    if failed.is_empty() {
        if let Err(e) = unregister(dir) { failed.push(e); }
    }
    if !failed.is_empty() {
        return Err(failed);
    }
    fs::remove_file(dir.join("thd.ini")).map_err(|e| vec![format!("thd.ini: {e}")])?;
    let mut left: Vec<String> = fs::read_dir(dir).into_iter().flatten().flatten().map(|f| f.file_name().to_string_lossy().into_owned()).filter(|n| !(me_left && n.eq_ignore_ascii_case("Setup.exe"))).collect();
    left.sort();
    if left.is_empty() && !me_left {
        let _ = fs::remove_dir(dir);
    }
    Ok(Removed { me_left, left })
}

/// Quita la entrada de «Aplicaciones instaladas» si es la de esta carpeta; la de otra instalación se queda.
#[cfg(windows)]
pub fn unregister(key: &str, dir: &Path) -> Result<(), String> {
    let hkcu = winreg::RegKey::predef(winreg::enums::HKEY_CURRENT_USER);
    let Ok(at) = hkcu.open_subkey(key).and_then(|k| k.get_value::<String, _>("InstallLocation")) else { return Ok(()) };
    if !at.eq_ignore_ascii_case(&dir.to_string_lossy()) && !same(Path::new(&at), dir) {
        return Ok(());
    }
    hkcu.delete_subkey_all(key).map_err(|e| format!("registro: {e}"))
}

/// Un programa abierto no se puede borrar a sí mismo: una orden de Windows lo intenta cada segundo hasta que se cierre, y
/// quita su carpeta si ha quedado vacía (rmdir sin /S no borra nada más).
#[cfg(windows)]
pub fn erase_later(exe: &Path) -> Result<(), String> {
    use std::os::windows::process::CommandExt;
    std::process::Command::new("cmd")
        .raw_arg(r#"/D /V:OFF /C "for /L %i in (1,1,60) do (del /F /Q "%THD_EXE%" 2>NUL & if not exist "%THD_EXE%" (rmdir "%THD_DIR%" 2>NUL & exit) else ping -n 2 127.0.0.1 >NUL)""#)
        .env("THD_EXE", exe)
        .env("THD_DIR", exe.parent().unwrap_or(exe))
        .current_dir(std::env::temp_dir())  // dentro de la carpeta no se dejaría borrar
        .creation_flags(0x0800_0000) // CREATE_NO_WINDOW
        .spawn().map(|_| ()).map_err(|e| format!("cmd: {e}"))
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Una instalación de mentira, con partida, ajustes y un acceso directo.
    fn fake(name: &str) -> PathBuf {
        let base = std::env::temp_dir().join(format!("thd-uninstall-{}-{name}", std::process::id()));
        let _ = fs::remove_dir_all(&base);
        let d = base.join("The Hunter's Dream (100% & más)");
        for sub in ["modules", "out/savedata-frozen", "update", "user/savedata"] { fs::create_dir_all(d.join(sub)).unwrap(); }
        for f in ["modules/eboot.bbm", "out/run.log", "update/Setup.exe", "user/savedata/a", "bbnative.exe", "bbnative.prev.exe", "bbfxc.exe", "Setup.exe", "thd.ini", "thd.ico", "settings.ini", LINK] { fs::write(d.join(f), "x").unwrap(); }
        fs::write(base.join("a.lnk"), "x").unwrap();
        fs::write(d.join("shortcuts.txt"), base.join("a.lnk").display().to_string()).unwrap();
        d
    }
    fn names(d: &Path) -> Vec<String> {
        let mut v: Vec<String> = fs::read_dir(d).unwrap().map(|f| f.unwrap().file_name().to_string_lossy().into_owned()).collect();
        v.sort();
        v
    }
    fn fine(_: &Path) -> Result<(), String> { Ok(()) }

    #[test]
    fn keeps_saves_and_settings() {
        let d = fake("keep");
        let r = remove(&d, &d.join("Setup.exe"), true, &fine).unwrap();
        assert_eq!(r, Removed { me_left: true, left: vec!["settings.ini".into(), "user".into()] });
        assert_eq!(names(&d), ["Setup.exe", "settings.ini", "user"]);
        assert!(d.join("user/savedata/a").exists() && !d.parent().unwrap().join("a.lnk").exists());
        fs::remove_dir_all(d.parent().unwrap()).unwrap();
    }

    #[test]
    fn removes_everything_from_another_setup() {
        let d = fake("all");
        let r = remove(&d, &std::env::current_exe().unwrap(), false, &fine).unwrap();
        assert_eq!(r, Removed { me_left: false, left: vec![] });
        assert!(!d.exists());
        fs::remove_dir_all(d.parent().unwrap()).unwrap();
    }

    #[test]
    fn leaves_foreign_files() {
        let d = fake("foreign");
        fs::write(d.join("notas.txt"), "x").unwrap();
        let r = remove(&d, &std::env::current_exe().unwrap(), false, &fine).unwrap();
        assert_eq!(r.left, ["notas.txt"]);
        assert_eq!(names(&d), ["notas.txt"]);
        fs::remove_dir_all(d.parent().unwrap()).unwrap();
    }

    /// Abrir «Setup.exe --uninstall» en una carpeta que no es la instalada no puede borrar nada.
    #[test]
    fn refuses_other_folders() {
        let d = fake("other");
        fs::remove_file(d.join("thd.ini")).unwrap();
        let before = names(&d);
        assert!(remove(&d, &d.join("Setup.exe"), false, &fine).is_err());
        assert_eq!(names(&d), before);
        fs::remove_dir_all(d.parent().unwrap()).unwrap();
    }

    #[test]
    fn can_be_repeated() {
        let d = fake("again");
        assert!(remove(&d, &d.join("Setup.exe"), true, &|_| Err("registro: no".into())).is_err());
        assert!(d.join("thd.ini").exists());
        assert!(remove(&d, &d.join("Setup.exe"), true, &fine).is_ok());
        fs::remove_dir_all(d.parent().unwrap()).unwrap();
    }

    /// Con el juego abierto no se borra nada. En Windows de verdad: el ejecutable abierto no se deja escribir.
    #[cfg(windows)]
    #[test]
    fn refuses_while_playing() {
        use std::os::windows::fs::OpenOptionsExt;
        let d = fake("open");
        let before = names(&d);
        let open = fs::OpenOptions::new().read(true).share_mode(1).open(d.join("bbnative.exe")).unwrap(); // FILE_SHARE_READ, como un .exe abierto
        assert!(remove(&d, &d.join("Setup.exe"), true, &fine).unwrap_err()[0].contains("sigue abierto"));
        assert_eq!(names(&d), before);
        drop(open);
        fs::remove_dir_all(d.parent().unwrap()).unwrap();
    }

    #[cfg(windows)]
    #[test]
    fn registry_only_its_own() {
        let key = format!(r"Software\TheHuntersDream-test-{}", std::process::id());
        let hkcu = winreg::RegKey::predef(winreg::enums::HKEY_CURRENT_USER);
        let d = fake("registry");
        hkcu.create_subkey(&key).unwrap().0.set_value("InstallLocation", &d.display().to_string()).unwrap();
        unregister(&key, Path::new(r"C:\otra")).unwrap();
        assert!(hkcu.open_subkey(&key).is_ok());
        unregister(&key, &d).unwrap();
        assert!(hkcu.open_subkey(&key).is_err());
        unregister(&key, &d).unwrap(); // ya no está: no es un fallo
        fs::remove_dir_all(d.parent().unwrap()).unwrap();
    }

    /// El programa abierto: no se deja borrar mientras lo esté, y después desaparece con su carpeta.
    #[cfg(windows)]
    #[test]
    fn erases_itself_after_closing() {
        let d = fake("self");
        let me = d.join("Setup.exe");
        fs::copy(std::path::Path::new(&std::env::var("WINDIR").unwrap()).join(r"System32\PING.EXE"), &me).unwrap();
        let mut running = std::process::Command::new(&me).args(["-n", "4", "127.0.0.1"]).stdout(std::process::Stdio::null()).spawn().unwrap();
        assert!(remove(&d, &me, false, &fine).unwrap().me_left);
        erase_later(&me).unwrap();
        std::thread::sleep(std::time::Duration::from_millis(1500));
        assert!(me.exists());
        running.wait().unwrap();
        std::thread::sleep(std::time::Duration::from_secs(4));
        assert!(!me.exists() && !d.exists());
        fs::remove_dir_all(d.parent().unwrap()).unwrap();
    }
}
