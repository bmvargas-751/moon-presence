//! Actualizar lo instalado (#93): buscar la última versión publicada, bajarla, comprobarla y cambiar el programa.
//! El juego avisa y abre «Setup.exe --update»; ese baja el Setup.exe nuevo y lo abre con «--apply CARPETA».

use crate::check::{self, Eboot};
use crate::install::{self, Plan};
use std::path::{Path, PathBuf};

pub const OWNER: &str = "bmvargas-751";
pub const REPO: &str = "bmvargas-751/moon-presence";
pub const LEGACY_REPO: &str = "bmvargas-751/the-hunters-dream";

/// Sube con cada cambio de los traductores que cambie su resultado: al actualizar, los shaders se compilan otra vez solo
/// si este número cambió. setup/build.sh compara su huella con setup/shaders.lock para que no se olvide.
pub const SHADERS: u32 = 1;
const SHADERS_FILE: &str = "shaders.version";

/// «0.2.0» o «v0.2.0», para comparar. Lo que no sea X.Y.Z no es una versión.
pub fn parse(v: &str) -> Option<[u32; 3]> {
    let mut it = v.trim().trim_start_matches('v').split('.').map(|n| n.parse().ok());
    let out = [it.next()??, it.next()??, it.next()??];
    it.next().is_none().then_some(out)
}

pub fn newer(candidate: &str, than: &str) -> bool {
    matches!((parse(candidate), parse(than)), (Some(a), Some(b)) if a > b)
}

/// La versión publicada: de dónde se baja Setup.exe, y cuánto pesa y qué sha256 tiene según GitHub.
#[derive(Clone, Debug, PartialEq)]
pub struct Release {
    pub version: String,
    pub url: String,
    pub size: u64,
    pub sha256: String,
}

pub fn release_from(json: &str) -> Result<Release, String> {
    let bad = |what: &str| format!("la respuesta de GitHub no se entiende: {what}");
    let j: serde_json::Value = serde_json::from_str(json).map_err(|e| bad(&e.to_string()))?;
    let version = j["tag_name"].as_str().filter(|v| parse(v).is_some()).ok_or_else(|| bad("versión"))?;
    let asset = j["assets"]
        .as_array()
        .and_then(|a| a.iter().find(|x| x["name"] == "Setup.exe" || x["name"] == "MoonPresence.exe"))
        .ok_or("esa versión aún no tiene Setup.exe: prueba en unos minutos")?;
    let url = asset["browser_download_url"]
        .as_str()
        .filter(|u| u.starts_with(&format!("https://github.com/{OWNER}/")))
        .ok_or_else(|| bad("dirección"))?;
    let sha256 = asset["digest"].as_str().and_then(|d| d.strip_prefix("sha256:")).filter(|h| h.len() == 64).ok_or_else(|| bad("sha256"))?;
    Ok(Release { version: version.trim_start_matches('v').into(), url: url.into(), size: asset["size"].as_u64().ok_or_else(|| bad("tamaño"))?, sha256: sha256.to_lowercase() })
}

/// Lo bajado tiene que ser exactamente lo publicado.
pub fn verify(data: &[u8], r: &Release) -> Result<(), String> {
    use sha2::Digest;
    if data.len() as u64 != r.size {
        return Err(format!("la descarga quedó a medias ({} de {} bytes)", data.len(), r.size));
    }
    let got: String = sha2::Sha256::digest(data).iter().map(|b| format!("{b:02x}")).collect();
    if got != r.sha256 {
        return Err("lo descargado no es lo publicado (no coincide el sha256)".into());
    }
    Ok(())
}

/// moon-presence.ini (o thd.ini) de vuelta a un Plan: con qué juego, actualización y DLC se instaló.
pub fn plan_of(dir: &Path) -> Result<Plan, String> {
    let path = install::ini_path(dir).ok_or_else(|| format!("en {} no hay nada instalado", dir.display()))?;
    let text = std::fs::read_to_string(&path).map_err(|e| format!("{}: {e}", path.display()))?;
    let get = |k: &str| text.lines().find_map(|l| l.strip_prefix(k)?.strip_prefix('=')).filter(|v| !v.is_empty()).map(PathBuf::from);
    Ok(Plan { game: get("game").ok_or("el archivo de rutas no dice dónde está el juego")?, patch: get("patch"), dlc: get("dlc"), target: dir.into(), ..Default::default() })
}

/// Actualiza las rutas del juego, actualización y DLC desde el lanzador sin recompilar los shaders.
pub fn save_routes(dir: &Path, game: &Path, patch: Option<&Path>, dlc: Option<&Path>) -> Result<Plan, String> {
    let g = check::check_game(game);
    if !g.ok() {
        return Err(format!("La carpeta del juego no sirve: falta {}", g.missing.join(", ")));
    }
    let effective_patch = match g.eboot {
        Eboot::Ok109 => None,
        Eboot::OtherVersion(_) => {
            let Some(p) = patch else {
                return Err("Tu carpeta del juego es anterior a la 1.09: elige también la actualización 1.09".into());
            };
            let eb = check::check_eboot(&p.join("eboot.bin"));
            if eb != Eboot::Ok109 {
                return Err(eb.explain());
            }
            Some(p.to_path_buf())
        }
        other => return Err(other.explain()),
    };
    let effective_dlc = match dlc {
        Some(d) if !d.as_os_str().is_empty() => {
            let (ok, _) = check::scan_dlc(d);
            if ok.is_empty() {
                return Err("En la carpeta de DLC elegida no hay ningún .pkg de Bloodborne (CUSA00900)".into());
            }
            Some(d.to_path_buf())
        }
        _ => None,
    };
    let plan = Plan { game: game.to_path_buf(), patch: effective_patch, dlc: effective_dlc, target: dir.to_path_buf(), ..Default::default() };
    install::write_ini(dir, &plan)?;
    Ok(plan)
}

/// Los shaders instalados valen si están los tres .pak y son de esta versión de los traductores. La 0.1.0 no dejaba el número.
pub fn shaders_current(dir: &Path) -> bool {
    let m = dir.join("modules");
    let v = std::fs::read_to_string(m.join(SHADERS_FILE)).ok().and_then(|t| t.trim().parse().ok()).unwrap_or(1);
    v == SHADERS && ["shaders.pak", "eboot.pak", "yebis-only.pak"].iter().all(|p| m.join(p).exists())
}

pub fn mark_shaders(dir: &Path) -> Result<(), String> {
    std::fs::write(dir.join("modules").join(SHADERS_FILE), format!("{SHADERS}\n")).map_err(|e| format!("{SHADERS_FILE}: {e}"))
}

/// Cambia un archivo por otro sin quedarse nunca sin ninguno: el nuevo se escribe aparte, el de antes queda en `prev` y,
/// si el nuevo no se puede leer después (un antivirus que lo retira), vuelve el de antes.
pub fn swap(at: &Path, prev: &Path, data: &[u8], settle: std::time::Duration) -> Result<(), String> {
    let name = at.file_name().unwrap_or_default().to_string_lossy().into_owned();
    let new = at.with_extension("new");
    let blocked = || format!("Windows no ha dejado instalar el {name} nuevo. Suele ser Microsoft Defender con una falsa alarma: míralo en Seguridad de Windows → Historial de protección. Sigue puesta la versión que tenías.");
    std::fs::write(&new, data).map_err(|e| format!("{name}: {e}"))?;
    let had = at.exists();
    if had {
        std::fs::rename(at, prev).map_err(|e| { let _ = std::fs::remove_file(&new); format!("{name}: {e}") })?;
    }
    let put = std::fs::rename(&new, at);
    if put.is_ok() {
        std::thread::sleep(settle);
    }
    if put.is_ok() && std::fs::read(at).is_ok_and(|d| d == data) {
        return Ok(());
    }
    let _ = std::fs::remove_file(&new);
    if had {
        let _ = std::fs::remove_file(at);
        std::fs::copy(prev, at).map_err(|e| format!("{} No se pudo recuperar: {e}", blocked()))?;
    }
    Err(blocked())
}

/// Espera a que nadie use esos archivos: un programa abierto no se deja escribir.
pub fn wait_free(files: &[PathBuf], limit: std::time::Duration) -> Result<(), String> {
    let end = std::time::Instant::now() + limit;
    for f in files.iter().filter(|f| f.exists()) {
        while std::fs::OpenOptions::new().write(true).open(f).is_err() {
            if std::time::Instant::now() > end {
                return Err(format!("{} sigue abierto: cierra el juego y prueba otra vez", f.file_name().unwrap_or_default().to_string_lossy()));
            }
            std::thread::sleep(std::time::Duration::from_millis(200));
        }
    }
    Ok(())
}

/// GET por HTTPS con WinHTTP, que ya trae Windows (certificados y proxy del sistema). Sigue las redirecciones de GitHub.
#[cfg(windows)]
pub fn get(url: &str, limit: u64, progress: &mut dyn FnMut(u64)) -> Result<Vec<u8>, String> {
    use windows_sys::Win32::Networking::WinHttp::*;
    struct Handle(*mut core::ffi::c_void);
    impl Drop for Handle {
        fn drop(&mut self) {
            if !self.0.is_null() { unsafe { WinHttpCloseHandle(self.0) }; }
        }
    }
    let wide = |s: &str| s.encode_utf16().chain([0]).collect::<Vec<u16>>();
    let fail = || format!("no se puede hablar con GitHub: ¿hay conexión? ({})", std::io::Error::last_os_error().raw_os_error().unwrap_or(0));
    let open = |h: *mut core::ffi::c_void| if h.is_null() { Err(fail()) } else { Ok(Handle(h)) };
    let rest = url.strip_prefix("https://").ok_or("la dirección no es https")?;
    let (host, path) = rest.split_once('/').ok_or("dirección sin ruta")?;
    unsafe {
        let agent = wide(concat!("moon-presence/", env!("CARGO_PKG_VERSION")));
        let s = open(WinHttpOpen(agent.as_ptr(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, core::ptr::null(), core::ptr::null(), 0))?;
        WinHttpSetTimeouts(s.0, 10_000, 10_000, 15_000, 30_000);
        let c = open(WinHttpConnect(s.0, wide(host).as_ptr(), INTERNET_DEFAULT_HTTPS_PORT, 0))?;
        let r = open(WinHttpOpenRequest(c.0, wide("GET").as_ptr(), wide(&format!("/{path}")).as_ptr(), core::ptr::null(), core::ptr::null(), core::ptr::null(), WINHTTP_FLAG_SECURE))?;
        if WinHttpSendRequest(r.0, core::ptr::null(), 0, core::ptr::null(), 0, 0, 0) == 0 || WinHttpReceiveResponse(r.0, core::ptr::null_mut()) == 0 {
            return Err(fail());
        }
        let (mut status, mut len) = (0u32, 4u32);
        WinHttpQueryHeaders(r.0, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, core::ptr::null(), (&mut status as *mut u32).cast(), &mut len, core::ptr::null_mut());
        if status != 200 {
            return Err(match status {
                403 | 429 => "GitHub pide esperar un rato antes de volver a preguntar".into(),
                404 => "todavía no hay ninguna versión publicada".into(),
                _ => format!("GitHub respondió {status}"),
            });
        }
        let (mut out, mut buf) = (Vec::new(), vec![0u8; 64 << 10]);
        loop {
            let mut n = 0u32;
            if WinHttpReadData(r.0, buf.as_mut_ptr().cast(), buf.len() as u32, &mut n) == 0 {
                return Err(fail());
            }
            if n == 0 {
                return Ok(out);
            }
            out.extend_from_slice(&buf[..n as usize]);
            if out.len() as u64 > limit {
                return Err("la descarga es más grande de lo publicado".into());
            }
            progress(out.len() as u64);
        }
    }
}

#[cfg(windows)]
pub fn latest() -> Result<Release, String> {
    let body = match get(&format!("https://api.github.com/repos/{REPO}/releases/latest"), 4 << 20, &mut |_| ()) {
        Ok(b) => b,
        Err(_) => get(&format!("https://api.github.com/repos/{LEGACY_REPO}/releases/latest"), 4 << 20, &mut |_| ())?,
    };
    release_from(&String::from_utf8_lossy(&body))
}

/// La versión que ya vio el juego, o la última si no se sabe. `releases/latest` de la API tarda un rato en enterarse de una
/// versión recién publicada, mientras github.com, al que pregunta el juego, ya la da: con la 0.5.7, el aviso del juego abría
/// esta ventana, aquí salía «ya tienes la última» y el jugador tenía que volver a pedirla desde el menú. Por eso se pide la
/// versión exacta por su etiqueta y, si GitHub aún no la da, se vuelve a preguntar unos segundos.
#[cfg(windows)]
pub fn release(wanted: Option<&str>, wait: &mut dyn FnMut(u32)) -> Result<Release, String> {
    let Some(v) = wanted.filter(|v| parse(v).is_some()) else { return latest() };
    let v = v.trim_start_matches('v');
    let mut last = String::new();
    for attempt in 0..8 {
        if attempt > 0 {
            wait(attempt);
            std::thread::sleep(std::time::Duration::from_secs(4));
        }
        for repo in [REPO, LEGACY_REPO] {
            match get(&format!("https://api.github.com/repos/{repo}/releases/tags/{v}"), 4 << 20, &mut |_| ()).and_then(|b| release_from(&String::from_utf8_lossy(&b))) {
                Ok(r) => return Ok(r),
                Err(e) => last = e,
            }
        }
        if let Ok(r) = latest() {
            if !newer(v, &r.version) {
                return Ok(r);
            }
        }
    }
    Err(format!("GitHub todavía no da la versión {v} ({last}): prueba en un minuto"))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tmp(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("thd-update-{}-{name}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(d.join("modules")).unwrap();
        d
    }

    #[test]
    fn versions() {
        assert!(newer("0.2.0", "0.1.0") && newer("v0.10.0", "0.9.9") && newer("1.0.0", "0.99.99"));
        assert!(!newer("0.1.0", "0.1.0") && !newer("0.1.0", "0.2.0") && !newer("beta", "0.1.0") && !newer("0.2", "0.1.0"));
    }

    #[test]
    fn release_and_verify() {
        let data = b"hola";
        let sha = "b221d9dbb083a7f33428d7c2a3c3198ae925614d70210e28716ccaa7cd4ddb79";
        let json = |name: &str, url: &str| format!(r#"{{"tag_name":"0.2.0","assets":[{{"name":"{name}","size":4,"digest":"sha256:{sha}","browser_download_url":"{url}"}}]}}"#);
        let good = format!("https://github.com/{REPO}/releases/download/0.2.0/Setup.exe");
        let legacy = format!("https://github.com/{LEGACY_REPO}/releases/download/0.2.0/Setup.exe");
        let r = release_from(&json("Setup.exe", &good)).unwrap();
        assert_eq!(r.version, "0.2.0");
        assert!(release_from(&json("Setup.exe", &legacy)).is_ok());
        assert!(verify(data, &r).is_ok());
        assert!(verify(b"hol", &r).is_err() && verify(b"hole", &r).is_err());
        assert!(release_from(&json("otro.zip", &good)).is_err());
        assert!(release_from(&json("Setup.exe", "https://example.com/Setup.exe")).is_err());
        assert!(release_from("<html>").is_err());
    }

    /// La descarga de verdad, desde GitHub: cargo test --target x86_64-pc-windows-gnu --lib -- --ignored (setup/test.sh)
    #[cfg(windows)]
    #[test]
    #[ignore]
    fn real_download() {
        let r = latest().unwrap();
        let mut last = 0;
        let data = get(&r.url, r.size, &mut |n| last = n).unwrap();
        println!("{} {} bytes", r.version, data.len());
        verify(&data, &r).unwrap();
        assert_eq!(last, r.size);
        assert!(get(&r.url, r.size - 1, &mut |_| ()).is_err());
        assert!(get(&format!("https://github.com/{REPO}/no-existe"), 1 << 20, &mut |_| ()).unwrap_err().contains("versión"));
        // la versión exacta que ofreció el juego, por su etiqueta
        let tagged = release(Some(&r.version), &mut |_| panic!("la {} ya está publicada", r.version)).unwrap();
        assert_eq!(tagged.version, r.version);
        assert!(tagged.url.contains(&format!("/{}/", r.version)));
        assert_eq!(release(None, &mut |_| ()).unwrap().version, r.version);
    }

    #[test]
    fn plan_round_trip() {
        let d = tmp("plan");
        let p = Plan { game: r"C:\Juegos\CUSA00900".into(), patch: None, dlc: Some(r"D:\a=b".into()), target: d.clone(), ..Default::default() };
        crate::install::write_ini(&d, &p).unwrap();
        let q = plan_of(&d).unwrap();
        assert_eq!((q.game.clone(), q.patch.clone(), q.dlc.clone(), q.target.clone()), (p.game.clone(), p.patch.clone(), p.dlc.clone(), p.target.clone()));
        // Compatibilidad con instalaciones previas que solo tenían thd.ini
        std::fs::remove_file(d.join(crate::install::INI)).unwrap();
        std::fs::write(d.join(crate::install::LEGACY_INI), crate::install::ini(&p)).unwrap();
        let q2 = plan_of(&d).unwrap();
        assert_eq!((q2.game, q2.patch, q2.dlc, q2.target), (p.game, p.patch, p.dlc, p.target));
        std::fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn shaders_version() {
        let d = tmp("shaders");
        assert!(!shaders_current(&d)); // faltan los .pak
        for p in ["shaders.pak", "eboot.pak", "yebis-only.pak"] { std::fs::write(d.join("modules").join(p), "x").unwrap(); }
        assert_eq!(shaders_current(&d), SHADERS == 1); // 0.1.0: sin número
        mark_shaders(&d).unwrap();
        assert!(shaders_current(&d));
        std::fs::write(d.join("modules").join(SHADERS_FILE), "999").unwrap();
        assert!(!shaders_current(&d));
        std::fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn swap_keeps_previous() {
        let d = tmp("swap");
        let (at, prev) = (d.join("a.exe"), d.join("a.prev.exe"));
        let now = std::time::Duration::ZERO;
        swap(&at, &prev, b"uno", now).unwrap(); // no había nada (lo borró el antivirus)
        swap(&at, &prev, b"dos", now).unwrap();
        assert_eq!((std::fs::read(&at).unwrap(), std::fs::read(&prev).unwrap()), (b"dos".to_vec(), b"uno".to_vec()));
        // un antivirus que retira el nuevo: vuelve el de antes
        let gone = at.clone();
        let t = std::thread::spawn(move || { std::thread::sleep(std::time::Duration::from_millis(100)); std::fs::remove_file(gone).unwrap(); });
        assert!(swap(&at, &prev, b"tres", std::time::Duration::from_millis(400)).is_err());
        t.join().unwrap();
        assert_eq!(std::fs::read(&at).unwrap(), b"dos");
        std::fs::remove_dir_all(d).unwrap();
    }
}
