//! Los shaders del juego, del disco a HLSL: lo que hacen tools/shaders/{unpack,embedded,yebis --only-bb,hlsl}.py.
//! Después, bbfxc.exe los compila con el d3dcompiler de Windows.

pub mod container;
pub mod gcn;
pub mod hlsl;

use sha1::{Digest, Sha1};
use std::collections::BTreeMap;
use std::io::Read;
use std::path::Path;

fn be32(d: &[u8], at: usize) -> Option<u32> { d.get(at..at + 4).map(|b| u32::from_be_bytes(b.try_into().unwrap())) }
fn le32(d: &[u8], at: usize) -> Option<u32> { d.get(at..at + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap())) }
fn le64(d: &[u8], at: usize) -> Option<u64> { d.get(at..at + 8).map(|b| u64::from_le_bytes(b.try_into().unwrap())) }
fn find(d: &[u8], pat: &[u8], from: usize) -> Option<usize> {
    d.get(from..)?.windows(pat.len()).position(|w| w == pat).map(|p| p + from)
}

/// DCX (DFLT): el contenido sin comprimir; si no es DCX, tal cual.
pub fn dcx(data: &[u8]) -> Result<Vec<u8>, String> {
    if !data.starts_with(b"DCX\0") {
        return Ok(data.to_vec());
    }
    let at = find(data, b"DCA\0", 0).ok_or("DCX sin DCA")?;
    let start = at + be32(data, at + 4).ok_or("DCX corto")? as usize;
    let mut out = Vec::new();
    flate2::read::ZlibDecoder::new(data.get(start..).ok_or("DCX corto")?).read_to_end(&mut out).map_err(|e| format!("DCX: {e}"))?;
    Ok(out)
}

/// (nombre, contenido) de cada archivo de un BND4 little-endian sin compresión interna.
pub fn bnd4(data: &[u8]) -> Result<Vec<(String, Vec<u8>)>, String> {
    if !data.starts_with(b"BND4") {
        return Err("no es BND4".into());
    }
    if data[9] != 0 {
        return Err("BND4 big-endian: sin implementar".into());
    }
    let count = le32(data, 12).ok_or("corto")? as usize;
    let entry = le64(data, 0x20).ok_or("corto")? as usize;
    let utf16 = data[0x30] != 0;
    let fmt = data[0x31].reverse_bits();
    let mut out = Vec::new();
    for i in 0..count {
        let at = 0x40 + i * entry;
        let size = le64(data, at + 8).ok_or("entrada fuera")? as usize;
        let mut p = at + 16;
        if fmt & 0x20 != 0 {
            p += 8;
        }
        let offset = le32(data, p).ok_or("entrada fuera")? as usize;
        p += 4;
        if fmt & 0x02 != 0 {
            p += 4;
        }
        let name_at = le32(data, p).ok_or("entrada fuera")? as usize;
        let name = if utf16 {
            let mut u = Vec::new();
            let mut e = name_at;
            while data.get(e..e + 2).is_some_and(|b| b != [0, 0]) {
                u.push(u16::from_le_bytes([data[e], data[e + 1]]));
                e += 2;
            }
            String::from_utf16_lossy(&u)
        } else {
            let end = data[name_at..].iter().position(|&b| b == 0).ok_or("nombre sin fin")?;
            data[name_at..name_at + end].iter().map(|&b| b as char).collect()
        };
        out.push((name, data.get(offset..offset + size).ok_or("archivo fuera del BND4")?.to_vec()));
    }
    Ok(out)
}

/// Los shaders de dvdroot_ps4/shader, sin repetir, con el nombre que les da unpack.py (sha1.ext), en orden.
/// Con varias carpetas (la de la actualización primero), cada paquete se toma de la primera que lo tenga.
pub fn game_shaders(dirs: &[std::path::PathBuf]) -> Result<Vec<(String, Vec<u8>)>, String> {
    let mut by_name = BTreeMap::new();
    for dir in dirs.iter().filter(|d| d.is_dir()) {
        for e in std::fs::read_dir(dir).map_err(|e| format!("{}: {e}", dir.display()))?.flatten() {
            let n = e.file_name().to_string_lossy().to_string();
            if n.contains(".shaderbnd") {
                by_name.entry(n).or_insert(e.path());
            }
        }
    }
    if by_name.is_empty() {
        return Err("no hay shaders en dvdroot_ps4/shader".into());
    }
    let packs: Vec<_> = by_name.into_values().collect();
    let mut seen = BTreeMap::new();
    for p in packs {
        let data = std::fs::read(&p).map_err(|e| format!("{}: {e}", p.display()))?;
        for (name, body) in bnd4(&dcx(&data)?)? {
            let sha: String = Sha1::digest(&body).iter().map(|b| format!("{b:02x}")).collect();
            let short = name.replace('\\', "/").rsplit('/').next().unwrap_or("").to_string();
            let ext = short.rsplit('.').next().unwrap_or("").to_lowercase();
            seen.entry(format!("{sha}.{ext}")).or_insert(body);
        }
    }
    Ok(seen.into_iter().collect())
}

/// Los shaders sueltos del eboot (Scaleform y CoreGraphics2), como embedded.py.
pub fn embedded(elf: &[u8]) -> Vec<(String, Vec<u8>)> {
    const HEADER: [u8; 4] = 0x20E2_0300u32.to_le_bytes();
    let mut starts = Vec::new();
    let mut at = 0;
    while let Some(m) = find(elf, b"Shdr", at) {
        at = m + 1;
        if m >= 3 && &elf[m - 3..m] == b"Orb" {
            continue;
        }
        if m >= 0x24 && elf[m - 0x24..m - 0x20] == HEADER {
            starts.push(m - 0x24);
        }
    }
    let mut out = Vec::new();
    for (k, &a) in starts.iter().enumerate() {
        let b = starts.get(k + 1).copied().unwrap_or(elf.len());
        let data = &elf[a..b.min(a + 0x20000)];
        if find(data, b"OrbShdr", 0).is_some() {
            out.push((format!("{a:08x}.sb"), data.to_vec()));
        }
    }
    out
}

/// {nombre: datos} del archivo de YEBIS dentro del eboot (TexUtil_D3D11\…), como texutil.find_archive.
pub fn yebis_archive(elf: &[u8]) -> Result<BTreeMap<String, Vec<u8>>, String> {
    const RECORD: usize = 256;
    let record = |o: i64| -> Option<(String, usize, usize)> {
        if o < 0 || o as usize + RECORD > elf.len() {
            return None;
        }
        let o = o as usize;
        let cut = |s: &[u8]| s.split(|&b| b == 0).next().unwrap_or(&[]).to_vec();
        let name = cut(&elf[o..o + 224]);
        let off = cut(&elf[o + 224..o + 240]);
        let size = cut(&elf[o + 240..o + RECORD]);
        let digits = |s: &[u8]| !s.is_empty() && s.iter().all(|c| c.is_ascii_digit());
        if name.is_empty() || !name.iter().all(|&c| (32..127).contains(&c)) || !digits(&off) || !digits(&size) {
            return None;
        }
        if elf[o + name.len()..o + 224].iter().any(|&b| b != 0) {
            return None;
        }
        let n = |s: &[u8]| String::from_utf8_lossy(s).parse::<usize>().ok();
        Some((String::from_utf8_lossy(&name).to_string(), n(&off)?, n(&size)?))
    };
    let marker = b"\0TexUtil_D3D11\\";
    let mut at = 0;
    let start = loop {
        let m = find(elf, marker, at).ok_or("no se encontró el archivo de YEBIS (TexUtil)")?;
        let s = m + marker.len();
        let end = elf[s..].iter().take(201).position(|&b| !(0x20..=0x7e).contains(&b));
        if let Some(e) = end {
            if elf[s + e] == 0 && e >= 1 {
                break m + 1;
            }
        }
        at = m + 1;
    };
    let mut o = start as i64;
    while record(o - RECORD as i64).is_some() {
        o -= RECORD as i64;
    }
    let mut records = Vec::new();
    while let Some(r) = record(o) {
        records.push(r);
        o += RECORD as i64;
    }
    let base = o as usize;
    let mut ordered = records.clone();
    ordered.sort_by_key(|r| r.1);
    if ordered.first().map(|r| r.1) != Some(0) || ordered.windows(2).any(|w| w[0].1 + w[0].2 != w[1].1) {
        return Err("los desplazamientos del archivo de YEBIS no son contiguos".into());
    }
    let last = ordered.last().unwrap();
    if base + last.1 + last.2 > elf.len() {
        return Err("el archivo de YEBIS se sale del ejecutable".into());
    }
    Ok(records.into_iter().map(|(n, off, size)| (n, elf[base + off..base + off + size].to_vec())).collect())
}

/// La clave con la que el host busca un shader: bytes 12..24 del último pie OrbShdr.
pub fn key(blob: &[u8]) -> Option<String> {
    let at = blob.windows(7).rposition(|w| w == b"OrbShdr")?;
    Some(blob.get(at + 12..at + 24)?.iter().map(|b| format!("{b:02x}")).collect())
}

/// Un shader de YEBIS de BB tal cual: los de vértices traen tres variantes (LS, VS y ES) y se traduce la VS.
pub fn translate_yebis(name: &str, blob: &[u8]) -> Result<(&'static str, String), String> {
    if name.rsplit('\\').next().unwrap_or("").starts_with("vs") {
        let mut at = 0x20;
        while at + 12 <= blob.len() {
            let size = le32(blob, at + 8).unwrap() as usize;
            if size == 0 {
                break;
            }
            let sh = container::Shader::parse(&blob[at + 12..])?;
            if sh.stage == "VS" {
                return Ok(("vs_5_0", hlsl::Tr::new(&sh)?.run()?));
            }
            at += 8 + size;
        }
        return Err(format!("{name}: sin variante VS"));
    }
    let sh = container::Shader::parse(blob.get(0x2C..).ok_or("corto")?)?;
    Ok(("ps_5_0", hlsl::Tr::new(&sh)?.run()?))
}

/// Traduce una lista de shaders a una carpeta: <clave>.hlsl y list.tsv (clave, perfil, nombre), para bbfxc.exe.
/// `each` se llama tras cada shader con (hechos, total). Devuelve (traducidos, fallos con su motivo).
pub fn translate_all(
    items: &[(String, Vec<u8>)], out: &Path, yebis: bool, each: &mut dyn FnMut(usize, usize),
) -> Result<(usize, Vec<String>), String> {
    std::fs::create_dir_all(out).map_err(|e| e.to_string())?;
    let mut list = String::new();
    let (mut good, mut bad) = (0, Vec::new());
    for (n, (name, data)) in items.iter().enumerate() {
        each(n, items.len());
        if data.starts_with(b"DXBC") {
            continue;
        }
        let r = if yebis {
            let k = key(data).ok_or("sin pie OrbShdr")?;
            translate_yebis(name, data).map(|(p, t)| (k, p, t))
        } else {
            hlsl::translate(data)
        };
        match r {
            Ok((k, p, text)) => {
                std::fs::write(out.join(format!("{k}.hlsl")), text).map_err(|e| e.to_string())?;
                list += &format!("{k}\t{p}\t{}\n", name.rsplit('\\').next().unwrap_or(name));
                good += 1;
            }
            Err(e) => bad.push(format!("{name}: {e}")),
        }
    }
    std::fs::write(out.join("list.tsv"), list).map_err(|e| e.to_string())?;
    Ok((good, bad))
}
