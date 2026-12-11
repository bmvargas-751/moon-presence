//! eboot.bin o .prx de PS4 -> módulo .bbm del host. El mismo formato que tools/host/pack.py, sin lista de nombres:
//! los imports van solo con su NID y el host empareja los que implementa calculando el NID de su nombre.

use crate::check::unself;

const PT_LOAD: u32 = 1;
const PT_DYNAMIC: u32 = 2;
const PT_TLS: u32 = 7;
const PT_SCE_RELRO: u32 = 0x6100_0010;
const PT_SCE_DYNLIBDATA: u32 = 0x6100_0000;
const PT_SCE_PROCPARAM: u32 = 0x6100_0001;
const PT_GNU_EH_FRAME: u32 = 0x6474_E550;
const DT_INIT: i64 = 0x0C;
const DT_FINI: i64 = 0x0D;
const DT_SCE_IMPORT_LIB: i64 = 0x6100_0015;
const DT_SCE_JMPREL: i64 = 0x6100_0029;
const DT_SCE_PLTRELSZ: i64 = 0x6100_002D;
const DT_SCE_RELA: i64 = 0x6100_002F;
const DT_SCE_RELASZ: i64 = 0x6100_0031;
const DT_SCE_STRTAB: i64 = 0x6100_0035;
const DT_SCE_STRSZ: i64 = 0x6100_0037;
const DT_SCE_SYMTAB: i64 = 0x6100_0039;
const DT_SCE_SYMTABSZ: i64 = 0x6100_003F;
const R_64: u32 = 1;
const R_GLOB_DAT: u32 = 6;
const R_JUMP_SLOT: u32 = 7;
const R_RELATIVE: u32 = 8;
const NONE: u32 = 0xFFFF_FFFF;
const TLS_READ: [u8; 9] = [0x64, 0x48, 0x8b, 0x04, 0x25, 0, 0, 0, 0];
const ID_ALPHABET: &[u8] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-";

#[derive(Clone, Copy)]
struct Seg { kind: u32, flags: u32, offset: u64, vaddr: u64, filesz: u64, memsz: u64, align: u64 }

fn rd<const N: usize>(d: &[u8], at: usize) -> Result<[u8; N], String> {
    d.get(at..at + N).map(|b| b.try_into().unwrap()).ok_or_else(|| format!("lectura fuera del archivo en {at:#x}"))
}
fn u16at(d: &[u8], at: usize) -> Result<u16, String> { Ok(u16::from_le_bytes(rd(d, at)?)) }
fn u32at(d: &[u8], at: usize) -> Result<u32, String> { Ok(u32::from_le_bytes(rd(d, at)?)) }
fn u64at(d: &[u8], at: usize) -> Result<u64, String> { Ok(u64::from_le_bytes(rd(d, at)?)) }
fn cstr(d: &[u8], at: usize) -> String {
    match d.get(at..) {
        Some(s) => String::from_utf8_lossy(s.split(|&b| b == 0).next().unwrap_or(b"")).to_string(),
        None => format!("<fuera de strtab:{at:#x}>"),
    }
}
fn decode_id(t: &str) -> Option<u64> {
    t.bytes().try_fold(0u64, |v, c| ID_ALPHABET.iter().position(|&a| a == c).map(|p| v * 64 + p as u64))
}
fn align(v: u64, to: u64) -> u64 { (v + to - 1) & !(to - 1) }

struct Image<'a> { data: &'a [u8], segs: Vec<Seg> }

impl Image<'_> {
    fn read(&self, vaddr: u64, size: usize) -> Result<Vec<u8>, String> {
        let s = self.segs.iter().find(|s| s.vaddr <= vaddr && vaddr + size as u64 <= s.vaddr + s.memsz)
            .ok_or_else(|| format!("lectura fuera de los segmentos: {vaddr:#x}"))?;
        let off = (vaddr - s.vaddr) as usize;
        let file = &self.data[s.offset as usize..(s.offset + s.filesz) as usize];
        let mut out = file.get(off..(off + size).min(file.len())).unwrap_or(&[]).to_vec();
        out.resize(size, 0);
        Ok(out)
    }
    fn end(&self) -> u64 { self.segs.iter().map(|s| s.vaddr + s.memsz).max().unwrap_or(0) }

    fn encoded(&self, addr: u64, enc: u8, hdr: u64) -> Result<(u64, u64), String> {
        let (size, signed) = match enc & 0x0F {
            0x00 | 0x04 => (8, false),
            0x03 => (4, false),
            0x0B => (4, true),
            0x0C => (8, true),
            _ => return Err(format!("codificación de eh_frame_hdr no soportada: {enc:#x}")),
        };
        let b = self.read(addr, size)?;
        let mut v = if size == 4 {
            let x = u32::from_le_bytes(b[..4].try_into().unwrap());
            if signed { x as i32 as i64 as u64 } else { x as u64 }
        } else {
            u64::from_le_bytes(b[..8].try_into().unwrap())
        };
        match enc & 0x70 {
            0x10 => v = v.wrapping_add(addr),
            0x30 => v = v.wrapping_add(hdr),
            0 => {}
            _ => return Err(format!("codificación de eh_frame_hdr no soportada: {enc:#x}")),
        }
        Ok((v, size as u64))
    }

    /// (hdr, hdr_end, eh_frame, eh_frame_end), como eh_frame_info de tools/ghidra/ps4flat.py.
    fn eh_frame(&self, all: &[Seg]) -> Result<Option<(u64, u64, u64, u64)>, String> {
        let Some(seg) = all.iter().find(|s| s.kind == PT_GNU_EH_FRAME && s.memsz != 0) else { return Ok(None) };
        let hdr = seg.vaddr;
        let h = self.read(hdr, 4)?;
        if h[0] != 1 {
            return Err(format!("versión de eh_frame_hdr inesperada: {}", h[0]));
        }
        let (eh, _) = self.encoded(hdr + 4, h[1], hdr)?;
        let (mut end, mut limit) = (eh, self.end());
        if eh < hdr {
            limit = hdr;
        }
        while end + 4 <= limit {
            let mut len = u32::from_le_bytes(self.read(end, 4)?.try_into().unwrap()) as u64;
            if len == 0 {
                end += 4;
                break;
            }
            if len == 0xFFFF_FFFF {
                len = u64::from_le_bytes(self.read(end + 4, 8)?.try_into().unwrap()) + 8;
            }
            end += 4 + len;
        }
        Ok(Some((hdr, hdr + seg.memsz, eh, end.min(limit))))
    }
}

struct Strings { blob: Vec<u8>, at: std::collections::HashMap<String, u32> }
impl Strings {
    fn intern(&mut self, t: &str) -> u32 {
        if let Some(&a) = self.at.get(t) {
            return a;
        }
        let a = self.blob.len() as u32;
        self.blob.extend_from_slice(t.as_bytes());
        self.blob.push(0);
        self.at.insert(t.to_string(), a);
        a
    }
}

/// Lo que se cuenta del módulo, para el registro de instalación.
pub struct Stats { pub segments: usize, pub relocs: usize, pub imports: usize, pub exports: usize, pub tls_patches: usize }

pub fn pack(file: &[u8]) -> Result<(Vec<u8>, Stats), String> {
    let owned;
    let data: &[u8] = if file.starts_with(b"\x7fELF") {
        file
    } else {
        owned = unself(file).map_err(|e| e.explain())?;
        &owned
    };
    if data.get(4) != Some(&2) || data.get(5) != Some(&1) {
        return Err("no es ELF64 little-endian".into());
    }
    let entry = u64at(data, 0x18)?;
    let phoff = u64at(data, 0x20)? as usize;
    let (phentsize, phnum) = (u16at(data, 0x36)? as usize, u16at(data, 0x38)? as usize);
    if phentsize != 56 {
        return Err(format!("tamaño de cabecera de programa inesperado: {phentsize}"));
    }
    let mut segs = Vec::new();
    for i in 0..phnum {
        let a = phoff + i * 56;
        segs.push(Seg {
            kind: u32at(data, a)?, flags: u32at(data, a + 4)?, offset: u64at(data, a + 8)?, vaddr: u64at(data, a + 16)?,
            filesz: u64at(data, a + 32)?, memsz: u64at(data, a + 40)?, align: u64at(data, a + 48)?,
        });
    }
    let find = |k: u32| segs.iter().find(|s| s.kind == k).copied();
    let (dyn_seg, dd_seg) = (find(PT_DYNAMIC).ok_or("sin PT_DYNAMIC")?, find(PT_SCE_DYNLIBDATA).ok_or("sin PT_SCE_DYNLIBDATA")?);
    let slice = |s: Seg| data.get(s.offset as usize..(s.offset + s.filesz) as usize).ok_or("segmento fuera del archivo");
    let (dynb, dd) = (slice(dyn_seg)?, slice(dd_seg)?);
    let mut entries = Vec::new();
    for off in (0..dynb.len().saturating_sub(15)).step_by(16) {
        let tag = u64at(dynb, off)? as i64;
        if tag == 0 {
            break;
        }
        entries.push((tag, u64at(dynb, off + 8)?));
    }
    let first = |t: i64| entries.iter().find(|e| e.0 == t).map(|e| e.1);
    let need = |t: i64| first(t).ok_or_else(|| format!("falta la etiqueta dinámica {t:#x}"));
    let sub = |a: u64, n: u64| dd.get(a as usize..(a + n) as usize).ok_or_else(|| "tabla fuera de DYNLIBDATA".to_string());
    let strtab = sub(need(DT_SCE_STRTAB)?, need(DT_SCE_STRSZ)?)?;
    let symb = sub(need(DT_SCE_SYMTAB)?, need(DT_SCE_SYMTABSZ)?)?;
    let mut libraries = std::collections::HashMap::new();
    for &(tag, val) in &entries {
        if tag == DT_SCE_IMPORT_LIB {
            libraries.insert((val >> 48) & 0xFFFF, cstr(strtab, (val & 0xFFFF_FFFF) as usize));
        }
    }
    // símbolos: (nombre, info, shndx, valor)
    let mut symbols = Vec::new();
    for off in (0..symb.len().saturating_sub(23)).step_by(24) {
        symbols.push((cstr(strtab, u32at(symb, off)? as usize), symb[off + 4], u16at(symb, off + 6)?, u64at(symb, off + 8)?));
    }
    let mut relocs = Vec::new();
    for (tab, size) in [(DT_SCE_JMPREL, DT_SCE_PLTRELSZ), (DT_SCE_RELA, DT_SCE_RELASZ)] {
        let (Some(t), Some(n)) = (first(tab), first(size)) else { continue };
        let blob = sub(t, n)?;
        for off in (0..blob.len().saturating_sub(23)).step_by(24) {
            let info = u64at(blob, off + 8)?;
            relocs.push((u64at(blob, off)?, (info >> 32) as usize, (info & 0xFFFF_FFFF) as u32, u64at(blob, off + 16)? as i64));
        }
    }

    let mut strings = Strings { blob: vec![0], at: [(String::new(), 0)].into_iter().collect() };
    let (mut imports, mut exports) = (Vec::<u8>::new(), Vec::<u8>::new());
    let mut import_of = std::collections::HashMap::new();
    let (mut nimport, mut nexport) = (0usize, 0usize);
    for (index, (name, info, shndx, value)) in symbols.iter().enumerate() {
        let parts: Vec<&str> = name.split('#').collect();
        if index == 0 || parts.len() != 3 {
            continue;
        }
        let kind = (info & 0xF) as u32;
        if *shndx != 0 {
            exports.extend(strings.intern(parts[0]).to_le_bytes());
            exports.extend(kind.to_le_bytes());
            exports.extend(value.to_le_bytes());
            nexport += 1;
            continue;
        }
        let lib = decode_id(parts[1]).and_then(|id| libraries.get(&id).cloned()).unwrap_or_else(|| "?".into());
        import_of.insert(index, nimport as u32);
        for v in [strings.intern(parts[0]), strings.intern(&lib), strings.intern(""), kind] {
            imports.extend(v.to_le_bytes());
        }
        nimport += 1;
    }

    let mut out_relocs = Vec::<u8>::new();
    let mut put = |where_: u64, kind: u32, import: u32, value: i64| {
        out_relocs.extend(where_.to_le_bytes());
        out_relocs.extend(kind.to_le_bytes());
        out_relocs.extend(import.to_le_bytes());
        out_relocs.extend(value.to_le_bytes());
    };
    let mut nreloc = 0usize;
    for &(where_, sym, kind, addend) in &relocs {
        if [R_64, R_GLOB_DAT, R_JUMP_SLOT].contains(&kind) {
            let extra = if kind == R_64 { addend } else { 0 };
            match import_of.get(&sym) {
                Some(&i) => put(where_, kind, i, extra),
                None => put(where_, R_RELATIVE, NONE, (symbols.get(sym).ok_or("símbolo fuera de la tabla")?.3 as i64).wrapping_add(extra)),
            }
        } else if kind == R_RELATIVE || (kind == 16 && symbols.get(sym).map(|s| s.0.is_empty()) == Some(true)) {
            put(where_, kind, NONE, addend);
        } else {
            return Err(format!("relocalización no prevista: tipo {kind}, símbolo {sym}"));
        }
        nreloc += 1;
    }

    let loads: Vec<Seg> = segs.iter().filter(|s| (s.kind == PT_LOAD || s.kind == PT_SCE_RELRO) && s.memsz != 0).copied().collect();
    let mut patches = Vec::<u32>::new();
    let mut strange = 0;
    for s in &loads {
        if s.flags & 1 == 0 {
            continue;
        }
        let blob = slice(*s)?;
        for p in 0..blob.len().saturating_sub(8) {
            if blob[p] != 0x64 {
                continue;
            }
            if blob[p..p + 9] == TLS_READ {
                patches.push((s.vaddr + p as u64) as u32);
            } else if (blob[p + 1] == 0x48 || blob[p + 1] == 0x4c) && blob[p + 2] == 0x8b
                && [0x04, 0x0c, 0x14, 0x1c, 0x24, 0x2c, 0x34, 0x3c].contains(&blob[p + 3]) && blob[p + 4] == 0x25 {
                strange += 1;
            }
        }
    }
    if strange != 0 {
        return Err(format!("{strange} lecturas de %fs con una forma que el host no sabe cambiar"));
    }

    let tls = find(PT_TLS);
    let proc_ = find(PT_SCE_PROCPARAM);
    let img = Image { data, segs: { let mut l = loads.clone(); l.sort_by_key(|s| s.vaddr); l } };
    let eh = img.eh_frame(&segs)?;
    let size = loads.iter().map(|s| s.vaddr + s.memsz).max().ok_or("sin segmentos")?;
    let head_size = (4 + 7 * 4 + 13 * 8 + 40 * loads.len() + out_relocs.len() + imports.len() + exports.len() + 4 * patches.len() + strings.blob.len()) as u64;
    let mut offset = align(head_size, 0x1000);
    let pad = (offset - head_size) as usize;
    let first_dyn = |t: i64| first(t).unwrap_or(0);
    let mut body = Vec::with_capacity(offset as usize + loads.iter().map(|s| s.filesz as usize).sum::<usize>());
    body.extend_from_slice(b"BBM1");
    for v in [loads.len(), nreloc, nimport, nexport, patches.len(), strings.blob.len(), proc_.is_some() as usize] {
        body.extend((v as u32).to_le_bytes());
    }
    let (eh0, eh1, eh2, eh3) = eh.unwrap_or((0, 0, 0, 0));
    for v in [
        entry, first_dyn(DT_INIT), first_dyn(DT_FINI), proc_.map_or(0, |p| p.vaddr),
        tls.map_or(0, |t| t.vaddr), tls.map_or(0, |t| t.filesz), tls.map_or(0, |t| t.memsz), tls.map_or(1, |t| t.align.max(1)),
        eh0, if eh.is_some() { eh1 - eh0 } else { 0 }, eh2, if eh.is_some() { eh3 - eh2 } else { 0 }, size,
    ] {
        body.extend(v.to_le_bytes());
    }
    for s in &loads {
        for v in [s.vaddr, s.memsz, s.filesz, s.flags as u64, offset] {
            body.extend(v.to_le_bytes());
        }
        offset += s.filesz;
    }
    body.extend(&out_relocs);
    body.extend(&imports);
    body.extend(&exports);
    for p in &patches {
        body.extend(p.to_le_bytes());
    }
    body.extend(&strings.blob);
    body.resize(body.len() + pad, 0);
    for s in &loads {
        body.extend(slice(*s)?);
    }
    Ok((body, Stats { segments: loads.len(), relocs: nreloc, imports: nimport, exports: nexport, tls_patches: patches.len() }))
}
