//! Copias de seguridad de las partidas (user/) en backups/, conservadas al desinstalar si se mantienen las partidas.

use std::fs;
use std::path::{Path, PathBuf};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct BackupInfo {
    pub name: String,
    pub label: String,
    pub path: PathBuf,
    pub files: usize,
    pub bytes: u64,
}

fn tree_stats(dir: &Path) -> (usize, u64) {
    let Ok(rd) = fs::read_dir(dir) else { return (0, 0) };
    let (mut files, mut bytes) = (0usize, 0u64);
    for e in rd.flatten() {
        let p = e.path();
        if let Ok(m) = fs::symlink_metadata(&p) {
            if m.is_dir() {
                let (f, b) = tree_stats(&p);
                files += f;
                bytes += b;
            } else if m.is_file() {
                files += 1;
                bytes += m.len();
            }
        }
    }
    (files, bytes)
}

fn copy_tree(src: &Path, dst: &Path) -> Result<(), String> {
    fs::create_dir_all(dst).map_err(|e| format!("{}: {e}", dst.display()))?;
    let rd = fs::read_dir(src).map_err(|e| format!("{}: {e}", src.display()))?;
    for e in rd {
        let e = e.map_err(|e| e.to_string())?;
        let (from, to) = (e.path(), dst.join(e.file_name()));
        let m = fs::symlink_metadata(&from).map_err(|e| format!("{}: {e}", from.display()))?;
        if m.is_dir() {
            copy_tree(&from, &to)?;
        } else if m.is_file() {
            fs::copy(&from, &to).map_err(|e| format!("{}: {e}", to.display()))?;
        }
    }
    Ok(())
}

/// Fecha civil UTC desde segundos Unix (algoritmo de Howard Hinnant), sin dependencias externas.
fn utc_stamp(secs: u64) -> (i32, u32, u32, u32, u32, u32) {
    let days = (secs / 86_400) as i64 + 719_468;
    let era = if days >= 0 { days } else { days - 146_096 } / 146_097;
    let doe = (days - era * 146_097) as u32;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146_096) / 365;
    let y = yoe as i64 + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let year = (y + if m <= 2 { 1 } else { 0 }) as i32;
    let rem = (secs % 86_400) as u32;
    (year, m, d, rem / 3600, (rem % 3600) / 60, rem % 60)
}

fn friendly_label(name: &str) -> String {
    // partida-20261214-183045 -> 2026-12-14 · 18:30:45 UTC
    let rest = name.strip_prefix("partida-").unwrap_or(name);
    if rest.len() >= 15 && rest.as_bytes()[8] == b'-' {
        let (d, t) = (&rest[..8], &rest[9..15]);
        let extra = &rest[15..];
        if d.chars().all(|c| c.is_ascii_digit()) && t.chars().all(|c| c.is_ascii_digit()) {
            return format!("{}-{}-{} · {}:{}:{}{}", &d[..4], &d[4..6], &d[6..8], &t[..2], &t[2..4], &t[4..6], extra);
        }
    }
    name.to_string()
}

pub fn has_saves(install_dir: &Path) -> bool {
    let (files, bytes) = tree_stats(&install_dir.join("user"));
    files > 0 && bytes > 0
}

pub fn save_stats(install_dir: &Path) -> (usize, u64) {
    tree_stats(&install_dir.join("user"))
}

pub fn list_backups(install_dir: &Path) -> Vec<BackupInfo> {
    let root = install_dir.join("backups");
    let Ok(rd) = fs::read_dir(&root) else { return Vec::new() };
    let mut out = Vec::new();
    for e in rd.flatten() {
        let path = e.path();
        if !path.is_dir() {
            continue;
        }
        let (files, bytes) = tree_stats(&path);
        if files == 0 {
            continue;
        }
        let name = e.file_name().to_string_lossy().into_owned();
        let label = friendly_label(&name);
        out.push(BackupInfo { name, label, path, files, bytes });
    }
    out.sort_by(|a, b| b.name.cmp(&a.name));
    out
}

pub fn create_backup(install_dir: &Path) -> Result<BackupInfo, String> {
    let user = install_dir.join("user");
    let (files, bytes) = tree_stats(&user);
    if files == 0 || bytes == 0 {
        return Err("Todavía no hay partidas guardadas para respaldar.".into());
    }
    let root = install_dir.join("backups");
    fs::create_dir_all(&root).map_err(|e| format!("backups: {e}"))?;
    let secs = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_secs();
    let (y, mo, d, h, mi, s) = utc_stamp(secs);
    let base = format!("partida-{y:04}{mo:02}{d:02}-{h:02}{mi:02}{s:02}");
    let mut name = base.clone();
    let mut n = 2usize;
    while root.join(&name).exists() {
        name = format!("{base}-{n}");
        n += 1;
    }
    let dst = root.join(&name);
    copy_tree(&user, &dst)?;
    let (files, bytes) = tree_stats(&dst);
    Ok(BackupInfo { label: friendly_label(&name), name, path: dst, files, bytes })
}

pub fn restore_backup(install_dir: &Path, backup_dir: &Path) -> Result<(), String> {
    crate::update::wait_free(&[install_dir.join("bbnative.exe")], Duration::ZERO)?;
    let (files, _) = tree_stats(backup_dir);
    if files == 0 {
        return Err("La copia de seguridad elegida está vacía o ya no existe.".into());
    }
    let user = install_dir.join("user");
    let stage = install_dir.join("user.restore-new");
    let prev = install_dir.join("user.restore-prev");
    let _ = fs::remove_dir_all(&stage);
    let _ = fs::remove_dir_all(&prev);
    copy_tree(backup_dir, &stage)?;
    let had_user = user.exists();
    if had_user {
        fs::rename(&user, &prev).map_err(|e| {
            let _ = fs::remove_dir_all(&stage);
            format!("no se puede mover la carpeta user actual: {e}")
        })?;
    }
    if let Err(e) = fs::rename(&stage, &user) {
        let _ = fs::remove_dir_all(&stage);
        if had_user {
            let _ = fs::rename(&prev, &user);
        }
        return Err(format!("no se pudo restaurar la copia: {e}"));
    }
    let _ = fs::remove_dir_all(&prev);
    Ok(())
}

pub fn delete_backup(install_dir: &Path, backup_dir: &Path) -> Result<(), String> {
    let root = install_dir.join("backups");
    if backup_dir.parent() != Some(root.as_path()) {
        return Err("ruta fuera de la carpeta de copias".into());
    }
    fs::remove_dir_all(backup_dir).map_err(|e| format!("{}: {e}", backup_dir.display()))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn backup_and_restore_cycle() {
        let dir = std::env::temp_dir().join(format!("mp-backup-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(dir.join("user/savedata")).unwrap();
        assert!(!has_saves(&dir));
        assert!(create_backup(&dir).is_err());

        fs::write(dir.join("user/savedata/slot0"), b"cazador-nivel-54").unwrap();
        assert!(has_saves(&dir));
        let b1 = create_backup(&dir).unwrap();
        assert_eq!(b1.files, 1);

        fs::write(dir.join("user/savedata/slot0"), b"partida-rota").unwrap();
        let list = list_backups(&dir);
        assert_eq!(list.len(), 1);

        restore_backup(&dir, &b1.path).unwrap();
        assert_eq!(fs::read(dir.join("user/savedata/slot0")).unwrap(), b"cazador-nivel-54");

        delete_backup(&dir, &b1.path).unwrap();
        assert!(list_backups(&dir).is_empty());
        let _ = fs::remove_dir_all(&dir);
    }
}
