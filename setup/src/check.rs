//! Comprobaciones de lo que da el jugador: el juego, la actualización 1.09 y los DLC (docs/INSTALL.md).
//! Solo lee carpetas ya volcadas: no descifra nada. Un eboot con segmentos cifrados se rechaza.

use sha2::{Digest, Sha256};
use std::fs;
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};

/// sha256 del ELF de Bloodborne 1.09 (CUSA00900) ya sacado del SELF: el único para el que está hecho el port.
pub const EBOOT_109: &str = "941f887a562aae054fac35af8cc8f27cf075f3d4cc2e029fb5ae2a663aaa5ae7";
const SELF_MAGIC: [u8; 4] = [0x4F, 0x15, 0x3D, 0x1D];
const PT_SCE_LIBVERSION: u32 = 0x6FFF_FF01;

/// Lo que se sabe de un eboot.bin.
#[derive(Clone, Debug, PartialEq)]
pub enum Eboot {
    Ok109,
    OtherVersion(String),
    Encrypted,
    Unreadable(String),
}

impl Eboot {
    pub fn explain(&self) -> String {
        match self {
            Eboot::Ok109 => "eboot.bin de la 1.09: correcto".into(),
            Eboot::OtherVersion(h) => format!(
                "eboot.bin de otra versión (sha256 {}…). El port solo funciona con la 1.09: falta la actualización",
                &h[..8]
            ),
            Eboot::Encrypted => "eboot.bin cifrado: hace falta un volcado de la consola, ya descifrado. Un .pkg de la tienda no vale".into(),
            Eboot::Unreadable(e) => format!("eboot.bin ilegible: {e}"),
        }
    }
}

fn u16le(d: &[u8], at: usize) -> Option<u16> { d.get(at..at + 2).map(|b| u16::from_le_bytes([b[0], b[1]])) }
fn u32le(d: &[u8], at: usize) -> Option<u32> { d.get(at..at + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap())) }
fn u64le(d: &[u8], at: usize) -> Option<u64> { d.get(at..at + 8).map(|b| u64::from_le_bytes(b.try_into().unwrap())) }

/// El ELF de un SELF con los segmentos en claro (el formato de los volcados). Igual que tools/inventory/ps4elf.py.
pub fn unself(data: &[u8]) -> Result<Vec<u8>, Eboot> {
    let bad = |m: &str| Eboot::Unreadable(m.to_string());
    if data.len() < 0x20 || data[..4] != SELF_MAGIC {
        return Err(bad("no es un SELF"));
    }
    let declared = u64le(data, 0x10).ok_or_else(|| bad("corto"))? as usize;
    let nseg = u16le(data, 0x18).ok_or_else(|| bad("corto"))? as usize;
    let eoff = 0x20 + nseg * 0x20;
    if data.get(eoff..eoff + 4) != Some(b"\x7fELF") {
        return Err(Eboot::Encrypted);
    }
    let phoff = u64le(data, eoff + 0x20).ok_or_else(|| bad("corto"))? as usize;
    let phentsize = u16le(data, eoff + 0x36).ok_or_else(|| bad("corto"))? as usize;
    let phnum = u16le(data, eoff + 0x38).ok_or_else(|| bad("corto"))? as usize;
    // cabeceras de programa: (tipo, desplazamiento, tamaño en el archivo)
    let mut ph = Vec::new();
    for i in 0..phnum {
        let at = eoff + phoff + i * phentsize;
        let kind = u32le(data, at).ok_or_else(|| bad("cabecera corta"))?;
        let off = u64le(data, at + 8).ok_or_else(|| bad("cabecera corta"))? as usize;
        let filesz = u64le(data, at + 32).ok_or_else(|| bad("cabecera corta"))? as usize;
        ph.push((kind, off, filesz));
    }
    let head_len = phoff + phnum * phentsize;
    let mut blocks: Vec<(usize, Vec<u8>)> = Vec::new();
    for i in 0..nseg {
        let at = 0x20 + i * 0x20;
        let flags = u64le(data, at).unwrap();
        let off = u64le(data, at + 8).unwrap() as usize;
        let csz = u64le(data, at + 16).unwrap() as usize;
        if flags & 0x800 == 0 {
            continue; // no es «por bloques»
        }
        let sid = ((flags >> 20) & 0xFFF) as usize;
        if sid >= phnum {
            return Err(bad("segmento a una cabecera inexistente"));
        }
        if flags & 0x2 != 0 {
            return Err(Eboot::Encrypted);
        }
        let chunk = data.get(off..off + csz).ok_or_else(|| bad("segmento fuera del archivo"))?;
        let chunk = if flags & 0x8 != 0 {
            let mut out = Vec::new();
            flate2::read::ZlibDecoder::new(chunk).read_to_end(&mut out).map_err(|e| bad(&e.to_string()))?;
            out
        } else {
            chunk.to_vec()
        };
        blocks.push((sid, chunk));
    }
    if declared < data.len() {
        let tail = &data[declared..];
        if let Some(sid) = (0..phnum).find(|&s| ph[s].0 == PT_SCE_LIBVERSION && ph[s].2 == tail.len() && !blocks.iter().any(|b| b.0 == s)) {
            blocks.push((sid, tail.to_vec()));
        }
    }
    let size = blocks.iter().map(|(s, _)| ph[*s].1 + ph[*s].2).chain([head_len]).max().unwrap();
    let mut image = vec![0u8; size];
    image[..head_len].copy_from_slice(data.get(eoff..eoff + head_len).ok_or_else(|| bad("cabeceras cortas"))?);
    for (sid, chunk) in &blocks {
        let (_, off, filesz) = ph[*sid];
        let n = chunk.len().min(filesz);
        image[off..off + n].copy_from_slice(&chunk[..n]);
    }
    Ok(image)
}

pub fn check_eboot(path: &Path) -> Eboot {
    let data = match fs::read(path) {
        Ok(d) => d,
        Err(e) => return Eboot::Unreadable(e.to_string()),
    };
    let elf = if data.starts_with(b"\x7fELF") {
        data
    } else {
        match unself(&data) {
            Ok(e) => e,
            Err(e) => return e,
        }
    };
    let hash: String = Sha256::digest(&elf).iter().map(|b| format!("{b:02x}")).collect();
    if hash == EBOOT_109 { Eboot::Ok109 } else { Eboot::OtherVersion(hash) }
}

/// Resultado de mirar la carpeta del juego.
#[derive(Clone, Debug)]
pub struct Game {
    pub missing: Vec<String>,
    pub eboot: Eboot,
}

impl Game {
    pub fn ok(&self) -> bool { self.missing.is_empty() }
}

pub fn check_game(dir: &Path) -> Game {
    let need = ["eboot.bin", "sce_module/libc.prx", "sce_module/libSceFios2.prx", "sce_sys/param.sfo", "dvdroot_ps4"];
    let missing = need.iter().filter(|n| !dir.join(n).exists()).map(|n| n.to_string()).collect::<Vec<_>>();
    let eboot = if dir.join("eboot.bin").exists() { check_eboot(&dir.join("eboot.bin")) } else { Eboot::Unreadable("no está".into()) };
    Game { missing, eboot }
}

/// Un DLC: su etiqueta (SPEXPANSIONDLC03…) y su nombre.
#[derive(Clone, Debug)]
pub struct Dlc {
    pub file: PathBuf,
    pub label: String,
    pub title: String,
}

/// Las claves de texto de un param.sfo.
fn sfo_values(sfo: &[u8]) -> Option<Vec<(String, String)>> {
    if sfo.len() < 20 || &sfo[..4] != b"\0PSF" {
        return None;
    }
    let (keys, values, n) = (u32le(sfo, 8)? as usize, u32le(sfo, 12)? as usize, u32le(sfo, 16)? as usize);
    let mut out = Vec::new();
    for i in 0..n.min(256) {
        let e = 20 + i * 16;
        let key = u16le(sfo, e)? as usize;
        let len = u32le(sfo, e + 4)? as usize;
        let at = u32le(sfo, e + 12)? as usize;
        let k = sfo.get(keys + key..)?.split(|&b| b == 0).next()?;
        let v = sfo.get(values + at..values + at + len)?.split(|&b| b == 0).next()?;
        out.push((String::from_utf8_lossy(k).to_string(), String::from_utf8_lossy(v).to_string()));
    }
    Some(out)
}

/// Qué es una carpeta volcada, por su sce_sys/param.sfo: «gd», el juego; «gp», una actualización.
pub fn folder_category(dir: &Path) -> Option<String> {
    let sfo = fs::read(dir.join("sce_sys/param.sfo")).ok()?;
    sfo_values(&sfo)?.into_iter().find(|(k, _)| k == "CATEGORY").map(|(_, v)| v)
}

/// Lee el param.sfo de un .pkg (entrada 0x1000, sin cifrar), como dlc_labels() en host/src/system.cpp.
pub fn read_dlc(path: &Path) -> Option<Dlc> {
    let mut f = fs::File::open(path).ok()?;
    let be = |p: &[u8]| u32::from_be_bytes(p[..4].try_into().unwrap());
    let mut head = [0u8; 0x20];
    f.read_exact(&mut head).ok()?;
    if be(&head) != 0x7F43_4E54 {
        return None;
    }
    let (count, table) = (be(&head[0x10..]).min(64) as usize, be(&head[0x18..]) as u64);
    let mut t = vec![0u8; count * 32];
    f.seek(SeekFrom::Start(table)).ok()?;
    f.read_exact(&mut t).ok()?;
    let mut sfo = Vec::new();
    for e in t.chunks(32) {
        let size = be(&e[0x14..]) as usize;
        if be(e) == 0x1000 && (20..=0x10000).contains(&size) {
            sfo.resize(size, 0);
            f.seek(SeekFrom::Start(be(&e[0x10..]) as u64)).ok()?;
            f.read_exact(&mut sfo).ok()?;
        }
    }
    let (mut category, mut title_id, mut content_id, mut title) = (String::new(), String::new(), String::new(), String::new());
    for (k, v) in sfo_values(&sfo)? {
        match k.as_str() {
            "CATEGORY" => category = v,
            "TITLE_ID" => title_id = v,
            "CONTENT_ID" => content_id = v,
            "TITLE" => title = v,
            _ => {}
        }
    }
    if category == "ac" && title_id == "CUSA00900" && content_id.len() == 36 {
        Some(Dlc { file: path.to_path_buf(), label: content_id[20..].to_string(), title })
    } else {
        None
    }
}

/// Los DLC de Bloodborne que hay en una carpeta, y los .pkg que no lo son.
pub fn scan_dlc(dir: &Path) -> (Vec<Dlc>, Vec<String>) {
    let (mut ok, mut other) = (Vec::new(), Vec::new());
    if let Ok(rd) = fs::read_dir(dir) {
        for e in rd.flatten() {
            let p = e.path();
            if p.extension().map(|x| x.eq_ignore_ascii_case("pkg")) != Some(true) {
                continue;
            }
            match read_dlc(&p) {
                Some(d) => ok.push(d),
                None => other.push(p.file_name().unwrap_or_default().to_string_lossy().to_string()),
            }
        }
    }
    (ok, other)
}
