//! shaders JUEGO SALIDA: traduce los shaders del juego (game/), los sueltos del eboot (eboot/) y los de YEBIS (yebis/),
//! como hace Setup.exe antes de compilarlos. Para compararlos con los de tools/shaders.
use std::path::Path;
use std::time::Instant;
use thd::shader;

fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let (game, out) = (Path::new(&a[0]), Path::new(&a[1]));
    let t = Instant::now();
    let elf = thd::check::unself(&std::fs::read(game.join("eboot.bin")).unwrap()).map_err(|e| e.explain()).unwrap();
    let groups: Vec<(&str, Vec<(String, Vec<u8>)>, bool)> = vec![
        ("game", shader::game_shaders(&[game.join("dvdroot_ps4/shader")]).unwrap(), false),
        ("eboot", shader::embedded(&elf), false),
        ("yebis", shader::yebis_archive(&elf).unwrap().into_iter().collect(), true),
    ];
    for (name, items, yebis) in groups {
        let (good, bad) = shader::translate_all(&items, &out.join(name), yebis, &mut |_, _| {}).unwrap();
        println!("{name}: {} archivos, {good} traducidos, {} sin traducir ({:.1} s)", items.len(), bad.len(), t.elapsed().as_secs_f32());
        for b in bad.iter().take(5) {
            println!("  {b}");
        }
    }
}
