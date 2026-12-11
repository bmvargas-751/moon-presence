//! pack SALIDA ARCHIVO...: lo mismo que hace Setup.exe al preparar los módulos.
fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let Some((out, files)) = a.split_first() else { return eprintln!("uso: pack SALIDA ARCHIVO...") };
    for f in files {
        let data = std::fs::read(f).expect(f);
        match thd::pack::pack(&data) {
            Ok((body, s)) => {
                let name = std::path::Path::new(f).file_stem().unwrap().to_string_lossy().to_string();
                std::fs::write(format!("{out}/{name}.bbm"), body).unwrap();
                println!("{name}: segmentos {}, relocalizaciones {}, imports {}, exports {}, parches {}", s.segments, s.relocs, s.imports, s.exports, s.tls_patches);
            }
            Err(e) => { eprintln!("{f}: {e}"); std::process::exit(1) }
        }
    }
}
