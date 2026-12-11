//! Comprueba desde la línea de órdenes lo mismo que Setup.exe: check JUEGO [ACTUALIZACIÓN] [DLC]
use std::path::Path;
use thd::check::*;

fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let Some(game) = a.first() else { return eprintln!("uso: check JUEGO [ACTUALIZACIÓN] [DLC]") };
    let g = check_game(Path::new(game));
    println!("juego: faltan {:?}; {}", g.missing, g.eboot.explain());
    if let Some(p) = a.get(1).filter(|p| !p.is_empty()) {
        println!("actualización: {}", check_eboot(&Path::new(p).join("eboot.bin")).explain());
    }
    if let Some(d) = a.get(2) {
        let (ok, other) = scan_dlc(Path::new(d));
        for x in ok { println!("DLC: {} ({})", x.label, x.title) }
        for x in other { println!("no es DLC de Bloodborne: {x}") }
    }
}
