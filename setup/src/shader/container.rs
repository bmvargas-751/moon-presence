//! Contenedor de los shaders de BB (*.vpo, *.ppo…): lo mismo que tools/shaders/container.py.

use super::gcn::{self, u32at};
use std::collections::BTreeMap;

/// Entrada de reflexión de un recurso: (tipo, paso, nombre).
pub type Res = (i64, i64, String);
/// Atributo: (tipo, semántica, índice, registro, nombre, nombre de la semántica).
pub type Attr = (i64, i64, i64, i64, String, String);

#[derive(Clone, Debug, Default)]
pub struct Hull { pub param: i64, pub max: f32, pub cps_in: i64, pub cps_out: i64, pub consts: i64, pub cp_stride: i64, pub inputs: i64 }

#[derive(Clone, Debug, Default)]
pub struct Shader {
    pub stage: String,
    pub words: Vec<u32>,
    pub slots: Vec<[u8; 4]>,
    pub key: String,
    pub regs: Vec<u32>,
    pub inputs: Vec<[u8; 4]>,
    pub exports: Vec<i64>,
    pub ps_inputs: Vec<i64>,
    pub clip: Option<(i64, i64)>,
    pub textures: BTreeMap<i64, Res>,
    pub uavs: BTreeMap<i64, Res>,
    pub cbuffers: BTreeMap<i64, Res>,
    pub attrs_in: Vec<Attr>,
    pub attrs_out: Vec<Attr>,
    pub hull: Hull,
    pub quad: bool,
    pub cps: i64,
    pub embedded: Vec<u32>,
    pub max_out: i64,
    pub copy: Option<Box<Shader>>,
}

fn latin1(b: &[u8]) -> String { b.iter().map(|&c| c as char).collect() }

fn find(d: &[u8], pat: &[u8]) -> Option<usize> { d.windows(pat.len()).position(|w| w == pat) }
fn rfind(d: &[u8], pat: &[u8]) -> Option<usize> { d.windows(pat.len()).rposition(|w| w == pat) }

fn clip(c: u32) -> Option<(i64, i64)> {
    if c & 0xFF != 0 { Some((13 + (c >> 21 & 1) as i64, (32 - (c & 0xFF).leading_zeros()) as i64)) } else { None }
}

impl Shader {
    pub fn parse(data: &[u8]) -> Result<Shader, String> {
        let programs = gcn::programs(data)?;
        let (stage, words, slots) = programs.first().cloned().ok_or("sin programas")?;
        let u32_ = |at: usize| u32at(data, at);
        let byte = |at: usize| data.get(at).copied().map(|b| b as i64).ok_or_else(|| format!("lectura fuera del shader en {at:#x}"));
        let u16_ = |at: usize| data.get(at..at + 2).map(|b| u16::from_le_bytes([b[0], b[1]]) as i64).ok_or_else(|| format!("lectura fuera en {at:#x}"));
        let foot = find(data, b"OrbShdr").ok_or("sin OrbShdr")?;
        let last = rfind(data, b"OrbShdr").unwrap();
        let key: String = data.get(last + 12..last + 24).ok_or("pie corto")?.iter().map(|b| format!("{b:02x}")).collect();
        let n = (u32_(0x34)? >> 24) as usize;
        let regs = (0..12).map(|i| u32_(0x44 + 4 * i)).collect::<Result<Vec<_>, _>>()?;
        let mut sh = Shader { stage: stage.to_string(), words, slots, key, regs, ..Default::default() };
        if stage == "VS" || stage == "DS" {
            sh.clip = clip(u32_(0x54)?);
        }
        if ["VS", "ES", "LS", "DS"].contains(&stage) {
            let mut at = if stage == "VS" || stage == "DS" { 0x58 } else { 0x50 };
            let (ni, no) = if at == 0x58 { (byte(at)? as usize, byte(at + 1)? as usize) } else { (byte(0x4C)? as usize, 0) };
            at += 4 + 4 * n;
            for i in 0..ni {
                let b = data.get(at + 4 * i..at + 4 * i + 4).ok_or("entradas fuera")?;
                sh.inputs.push([b[0], b[1], b[2], b[3]]);
            }
            at += 4 * ni;
            for i in 0..no {
                sh.exports.push(u16_(at + 2 * i)?);
            }
        } else if stage == "PS" {
            let ni = byte(0x6C)? as usize;
            for i in 0..ni {
                sh.ps_inputs.push(u16_(0x70 + 4 * n + 2 * i)?);
            }
        } else if stage == "GS" {
            sh.max_out = u32_(0x68)? as i64;
            let at = 0x6C + 4 * n;
            let (_, cw, cs) = programs.get(1).cloned().ok_or("GS sin copia")?;
            let no = byte(at + 0x25)? as usize;
            let at2 = at + 0x28 + 4 * (u32_(at)? >> 24) as usize;
            let mut copy = Shader {
                stage: "COPY".into(), words: cw, slots: cs, max_out: sh.max_out, regs: sh.regs.clone(), clip: clip(u32_(at + 0x20)?),
                ..Default::default()
            };
            for i in 0..no {
                copy.exports.push(u16_(at2 + 2 * i)?);
            }
            sh.copy = Some(Box::new(copy));
        }
        sh.reflection(data, 0x24 + u32_(0x10)? as usize)?;
        if stage == "HS" {
            let param = u32_(0x4C)? as i64;
            let top = f32::from_bits(u32_(0x50)?);
            let (cin, cout, consts, stride) = (u32_(0x58)? as i64, u32_(0x5C)? as i64, u32_(0x60)? as i64, u32_(0x64)? as i64);
            let regs: Vec<i64> = sh.attrs_in.iter().filter(|a| a.1 == 36).map(|a| a.3).collect();
            let inputs = regs.iter().max().ok_or("HS sin entradas")? + 1;
            sh.hull = Hull { param, max: top, cps_in: cin, cps_out: cout, consts, cp_stride: stride, inputs };
        } else if stage == "DS" {
            sh.quad = sh.attrs_in.iter().any(|a| a.1 == 42 && a.0 == 1);
            sh.cps = if !sh.quad { 3 } else if sh.attrs_in.iter().any(|a| a.4.contains("uv_radius")) { 2 } else { 1 };
        }
        let dqw = (u32_(0x38)? & 0xFFFF) as usize;
        if dqw != 0 {
            sh.embedded = (0..dqw * 4).map(|i| u32_(foot + 0x1C + 4 * i)).collect::<Result<Vec<_>, _>>()?;
        }
        Ok(sh)
    }

    fn text(data: &[u8], at: usize) -> Result<String, String> {
        let at = at + u32at(data, at)? as usize;
        let end = data.get(at..).and_then(|s| s.iter().position(|&b| b == 0)).ok_or("texto sin fin")?;
        Ok(latin1(&data[at..at + end]))
    }

    fn reflection(&mut self, d: &[u8], mut at: usize) -> Result<(), String> {
        let (nb, _nc, ne, ns) = (u32at(d, at)? as usize, u32at(d, at + 4)?, u32at(d, at + 8)? as usize, u32at(d, at + 12)? as usize);
        let (ni, no) = (*d.get(at + 16).ok_or("corto")? as usize, *d.get(at + 17).ok_or("corto")? as usize);
        at += 0x1C;
        for _ in 0..nb {
            let (slot, stride) = (u32at(d, at)? as i64, u32at(d, at + 4)? as i64);
            let kind = *d.get(at + 8).ok_or("corto")? as i64;
            let entry = (kind, stride, Self::text(d, at + 20)?);
            if kind == 22 {
                self.cbuffers.insert(slot, entry);
            } else if (12..22).contains(&kind) {
                self.uavs.insert(slot, entry);
            } else {
                self.textures.insert(slot, entry);
            }
            at += 24;
        }
        at += 36 * ne + 16 * ns;
        for i in 0..ni + no {
            let b = d.get(at..at + 4).ok_or("atributo fuera")?;
            let a = (b[0] as i64, b[1] as i64, b[2] as i64, b[3] as i64, Self::text(d, at + 8)?, Self::text(d, at + 12)?);
            if i < ni { self.attrs_in.push(a) } else { self.attrs_out.push(a) }
            at += 16;
        }
        Ok(())
    }
}
