//! Iconos propios de Moon Presence (sin arte del juego en el repositorio) y composición local del fondo desde la copia del jugador.

use std::fs;
use std::path::Path;

/// Dibuja el emblema de Moon Presence (medallón oscuro, anillo astral y luna creciente dorada con halo carmesí sutil) en RGBA.
pub fn emblem_rgba(n: usize, badge_bg: bool) -> Vec<u8> {
    let mut rgba = vec![0u8; n * n * 4];
    let s = n as f32;
    let (cx, cy) = (s * 0.5, s * 0.5);
    let r_badge = s * 0.46;
    let r_ring = s * 0.39;
    let r_moon = s * 0.285;
    let (cut_x, cut_y, r_cut) = (s * 0.595, s * 0.425, s * 0.245);
    let aa = (s / 64.0).max(1.0);

    for y in 0..n {
        for x in 0..n {
            let (fx, fy) = (x as f32 + 0.5, y as f32 + 0.5);
            let dc = ((fx - cx).powi(2) + (fy - cy).powi(2)).sqrt();
            let d_cut = ((fx - cut_x).powi(2) + (fy - cut_y).powi(2)).sqrt();

            let (mut r, mut g, mut b, mut a) = (0.0f32, 0.0f32, 0.0f32, 0.0f32);

            if badge_bg {
                let bg_a = ((r_badge - dc) / aa + 0.5).clamp(0.0, 1.0);
                if bg_a > 0.0 {
                    // Fondo obsidiana nocturna con resplandor carmesí/dorado muy tenue en el centro
                    let glow = (1.0 - (dc / r_badge).clamp(0.0, 1.0)).powi(2);
                    r = 14.0 + 28.0 * glow;
                    g = 13.0 + 14.0 * glow;
                    b = 18.0 + 16.0 * glow;
                    a = bg_a;

                    // Borde exterior de latón oscuro
                    let rim = (1.0 - ((dc - (r_badge - aa * 0.8)).abs() / (aa * 0.9))).clamp(0.0, 1.0);
                    if rim > 0.0 {
                        r = r * (1.0 - rim * 0.55) + 168.0 * rim * 0.55;
                        g = g * (1.0 - rim * 0.55) + 134.0 * rim * 0.55;
                        b = b * (1.0 - rim * 0.55) + 74.0 * rim * 0.55;
                    }
                }
            }

            // Anillo de reloj astral fino
            let ring_w = (s * 0.012).max(0.8);
            let ring_a = (1.0 - ((dc - r_ring).abs() / (ring_w + aa * 0.5))).clamp(0.0, 1.0) * 0.55;
            if ring_a > 0.0 {
                let out_a = a + ring_a * (1.0 - a);
                if out_a > 0.0 {
                    r = (r * a + 196.0 * ring_a) / out_a;
                    g = (g * a + 158.0 * ring_a) / out_a;
                    b = (b * a + 88.0 * ring_a) / out_a;
                    a = out_a;
                }
            }

            // Halo carmesí tenue detrás de la luna creciente
            let halo = (1.0 - ((dc - r_moon).max(0.0) / (s * 0.07))).clamp(0.0, 1.0)
                * ((d_cut - r_cut * 0.92) / (s * 0.06)).clamp(0.0, 1.0)
                * 0.28;
            if halo > 0.0 && badge_bg {
                r = (r + 150.0 * halo).min(255.0);
                g = (g + 38.0 * halo).min(255.0);
                b = (b + 44.0 * halo).min(255.0);
            }

            // Luna creciente dorada principal
            let outer = ((r_moon - dc) / aa + 0.5).clamp(0.0, 1.0);
            let inner = ((d_cut - r_cut) / aa + 0.5).clamp(0.0, 1.0);
            let moon_a = outer * inner;
            if moon_a > 0.0 {
                // Ligero degradado marfil-dorado de arriba abajo
                let t = ((fy - (cy - r_moon)) / (r_moon * 2.0)).clamp(0.0, 1.0);
                let mr = 238.0 - 34.0 * t;
                let mg = 206.0 - 44.0 * t;
                let mb = 138.0 - 50.0 * t;
                let out_a = moon_a + a * (1.0 - moon_a);
                r = (mr * moon_a + r * a * (1.0 - moon_a)) / out_a;
                g = (mg * moon_a + g * a * (1.0 - moon_a)) / out_a;
                b = (mb * moon_a + b * a * (1.0 - moon_a)) / out_a;
                a = out_a;
            }

            let i = (y * n + x) * 4;
            rgba[i] = r.round().clamp(0.0, 255.0) as u8;
            rgba[i + 1] = g.round().clamp(0.0, 255.0) as u8;
            rgba[i + 2] = b.round().clamp(0.0, 255.0) as u8;
            rgba[i + 3] = (a * 255.0).round().clamp(0.0, 255.0) as u8;
        }
    }
    rgba
}

/// Codifica un PNG RGBA en un contenedor .ico de Windows (256×256, 32 bits).
pub fn png_to_ico(png_bytes: &[u8]) -> Vec<u8> {
    let mut ico = vec![0u8, 0, 1, 0, 1, 0];
    ico.extend([0u8, 0, 0, 0, 1, 0, 32, 0]); // 0 = 256×256, sin paleta, 1 plano, 32 bits
    ico.extend((png_bytes.len() as u32).to_le_bytes());
    ico.extend(22u32.to_le_bytes());
    ico.extend_from_slice(png_bytes);
    ico
}

/// Genera launcher.ico (256×256) para los accesos directos de «Moon Presence».
pub fn launcher_ico() -> Result<Vec<u8>, String> {
    let n = 256usize;
    let rgba = emblem_rgba(n, true);
    let mut png_bytes = Vec::new();
    {
        let mut enc = png::Encoder::new(&mut png_bytes, n as u32, n as u32);
        enc.set_color(png::ColorType::Rgba);
        enc.set_depth(png::BitDepth::Eight);
        let mut w = enc.write_header().map_err(|e| e.to_string())?;
        w.write_image_data(&rgba).map_err(|e| e.to_string())?;
    }
    Ok(png_to_ico(&png_bytes))
}

/// Decodifica un PNG de 8 o 16 bits (RGB, RGBA, paleta o gris) a RGBA de 8 bits.
pub fn decode_png_rgba(bytes: &[u8]) -> Option<(usize, usize, Vec<u8>)> {
    let mut dec = png::Decoder::new(std::io::Cursor::new(bytes));
    dec.set_transformations(png::Transformations::EXPAND | png::Transformations::STRIP_16);
    let mut reader = dec.read_info().ok()?;
    let mut buf = vec![0u8; reader.output_buffer_size()?];
    let info = reader.next_frame(&mut buf).ok()?;
    let (w, h) = (info.width as usize, info.height as usize);
    if w == 0 || h == 0 || w > 8192 || h > 8192 {
        return None;
    }
    let data = &buf[..info.buffer_size()];
    let mut rgba = Vec::with_capacity(w * h * 4);
    match info.color_type {
        png::ColorType::Rgba => rgba.extend_from_slice(data),
        png::ColorType::Rgb => {
            for px in data.chunks_exact(3) {
                rgba.extend_from_slice(&[px[0], px[1], px[2], 255]);
            }
        }
        png::ColorType::GrayscaleAlpha => {
            for px in data.chunks_exact(2) {
                rgba.extend_from_slice(&[px[0], px[0], px[0], px[1]]);
            }
        }
        png::ColorType::Grayscale => {
            for &g in data {
                rgba.extend_from_slice(&[g, g, g, 255]);
            }
        }
        png::ColorType::Indexed => return None,
    }
    (rgba.len() == w * h * 4).then_some((w, h, rgba))
}

/// Carga sce_sys/pic1.png o sce_sys/pic0.png del propio volcado del jugador y lo prepara como cabecera oscura de `out_w × out_h`
/// con viñeteado y degradado hacia `#0D0D11`, garantizando contraste alto bajo el título y las pestañas.
pub fn load_hero_backdrop(game: &Path, patch: Option<&Path>, out_w: usize, out_h: usize) -> Option<Vec<u8>> {
    let candidate = |rel: &str| -> Option<Vec<u8>> {
        if let Some(p) = patch {
            if let Ok(b) = fs::read(p.join(rel)) {
                return Some(b);
            }
        }
        fs::read(game.join(rel)).ok()
    };
    let bytes = candidate("sce_sys/pic1.png").or_else(|| candidate("sce_sys/pic0.png"))?;
    let (sw, sh, src) = decode_png_rgba(&bytes)?;
    if sw < 16 || sh < 16 {
        return None;
    }

    // Recorte panorámico centrado-alto (para conservar siluetas y arquitectura en 16:9 -> banner ancho)
    let target_aspect = out_w as f32 / out_h as f32;
    let src_aspect = sw as f32 / sh as f32;
    let (crop_x, crop_y, crop_w, crop_h) = if src_aspect > target_aspect {
        let cw = sh as f32 * target_aspect;
        ((sw as f32 - cw) * 0.5, 0.0, cw, sh as f32)
    } else {
        let ch = sw as f32 / target_aspect;
        (0.0, (sh as f32 - ch) * 0.24, sw as f32, ch)
    };

    let (bg_r, bg_g, bg_b) = (13.0f32, 13.0f32, 17.0f32);
    let mut out = vec![0u8; out_w * out_h * 4];
    for y in 0..out_h {
        let v = (y as f32 + 0.5) / out_h as f32;
        let sy = (crop_y + v * crop_h).clamp(0.0, (sh - 1) as f32);
        let y0 = sy.floor() as usize;
        let y1 = (y0 + 1).min(sh - 1);
        let fy = sy - y0 as f32;

        // Transparencia vertical: borde superior discreto y fundido total abajo hacia el panel
        let top_vis = (v / 0.18).clamp(0.35, 1.0);
        let bot_vis = ((1.0 - v) / 0.42).clamp(0.0, 1.0).powf(1.25);

        for x in 0..out_w {
            let u = (x as f32 + 0.5) / out_w as f32;
            let sx = (crop_x + u * crop_w).clamp(0.0, (sw - 1) as f32);
            let x0 = sx.floor() as usize;
            let x1 = (x0 + 1).min(sw - 1);
            let fx = sx - x0 as f32;

            let sample = |px: usize, py: usize, ch: usize| src[(py * sw + px) * 4 + ch] as f32;
            let bilerp = |ch: usize| {
                let t = sample(x0, y0, ch) * (1.0 - fx) + sample(x1, y0, ch) * fx;
                let b = sample(x0, y1, ch) * (1.0 - fx) + sample(x1, y1, ch) * fx;
                t * (1.0 - fy) + b * fy
            };
            let (mut r, mut g, mut b) = (bilerp(0), bilerp(1), bilerp(2));

            // Tono nocturno ligeramente desaturado para que armonice con el dorado lámpara
            let luma = 0.299 * r + 0.587 * g + 0.114 * b;
            r = luma * 0.32 + r * 0.68;
            g = luma * 0.32 + g * 0.66;
            b = luma * 0.32 + b * 0.70;

            // Zona izquierda reservada al título (contraste >11:1), abriéndose hacia la derecha
            let horiz_vis = ((u - 0.12) / 0.58).clamp(0.0, 1.0).powf(1.15) * 0.52 + 0.06;
            let right_edge = ((1.0 - u) / 0.08).clamp(0.35, 1.0);
            let vis = (horiz_vis * top_vis * bot_vis * right_edge).clamp(0.0, 0.56);

            let fr = bg_r * (1.0 - vis) + r * vis;
            let fg = bg_g * (1.0 - vis) + g * vis;
            let fb = bg_b * (1.0 - vis) + b * vis;

            let i = (y * out_w + x) * 4;
            out[i] = fr.round().clamp(0.0, 255.0) as u8;
            out[i + 1] = fg.round().clamp(0.0, 255.0) as u8;
            out[i + 2] = fb.round().clamp(0.0, 255.0) as u8;
            out[i + 3] = 255;
        }
    }
    Some(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn generates_valid_launcher_ico() {
        let ico = launcher_ico().unwrap();
        assert!(ico.len() > 500);
        assert_eq!(&ico[..6], &[0, 0, 1, 0, 1, 0]);
        assert_eq!(&ico[22..30], b"\x89PNG\r\n\x1a\n");
        let (w, h, rgba) = decode_png_rgba(&ico[22..]).unwrap();
        assert_eq!((w, h, rgba.len()), (256, 256, 256 * 256 * 4));
    }

    #[test]
    fn composites_local_hero_png() {
        let dir = std::env::temp_dir().join(format!("mp-art-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(dir.join("sce_sys")).unwrap();

        let mut png_bytes = Vec::new();
        {
            let mut enc = png::Encoder::new(&mut png_bytes, 64, 36);
            enc.set_color(png::ColorType::Rgb);
            enc.set_depth(png::BitDepth::Eight);
            let mut w = enc.write_header().unwrap();
            w.write_image_data(&vec![200u8; 64 * 36 * 3]).unwrap();
        }
        fs::write(dir.join("sce_sys/pic1.png"), png_bytes).unwrap();

        let hero = load_hero_backdrop(&dir, None, 120, 40).unwrap();
        assert_eq!(hero.len(), 120 * 40 * 4);
        // La esquina inferior debe fundirse por completo hacia el color del panel (13, 13, 17)
        let last = &hero[(39 * 120 + 10) * 4..(39 * 120 + 11) * 4];
        assert!(last[0] <= 20 && last[1] <= 20 && last[2] <= 24 && last[3] == 255);
        let _ = fs::remove_dir_all(&dir);
    }
}
