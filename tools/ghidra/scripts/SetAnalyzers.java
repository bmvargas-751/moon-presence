// Activa o desactiva los analizadores que usan el decompilador, para analizar un ejecutable
// grande por etapas (tools/ghidra/staged.sh). Ghidra sin ventana solo guarda el programa al
// final de cada ejecución: separar la parte del decompilador, la más larga, hace que un corte no
// se lleve también el resto del análisis.
//
// Uso (-preScript o -postScript):
//   SetAnalyzers.java list              lista los analizadores y si están activos
//   SetAnalyzers.java skip-decompiler   desactiva los del decompilador
//   SetAnalyzers.java no-const          apaga «x86 Constant Reference Analyzer» (plan B para DS3 PC: en
//                                       d3d11.dll conserva el 92 % de las referencias a cadenas)
//   SetAnalyzers.java only-switch       apaga todos los analizadores menos «Decompiler Switch Analysis»:
//                                       etapa 3 de DS3 PC, que no repite lo ya analizado en la etapa 2
//   SetAnalyzers.java like-ps4          como en los análisis de BB y DS3 PS4: switch y convención
//                                       de llamada activos, Parameter ID apagado. En un ELF viene
//                                       apagado por defecto; en un PE viene activo y decompila cada
//                                       función (en DS3 PC, 222.420): lo más probable es que fuera lo
//                                       que alargó el intento cortado del 2026-12-06.
// Se pueden dar varios modos seguidos: SetAnalyzers.java skip-decompiler no-const
// Falla si falta alguno de los nombres: así un cambio de versión de Ghidra no pasa en silencio.
//@category Bloodborne

import ghidra.app.script.GhidraScript;

import java.util.List;
import java.util.Map;
import java.util.TreeMap;

public class SetAnalyzers extends GhidraScript {
    // Nombres de Ghidra 12.2 (DecompilerSwitchAnalyzer, DecompilerFunctionAnalyzer,
    // DecompilerCallConventionAnalyzer en Features/Decompiler).
    private static final List<String> DECOMPILER = List.of(
        "Decompiler Switch Analysis",
        "Decompiler Parameter ID",
        "Call Convention ID");
    private static final String CONST = "x86 Constant Reference Analyzer";

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        String[] modes = args.length > 0 ? args : new String[] {"list"};
        Map<String, String> opts = new TreeMap<>(getCurrentAnalysisOptionsAndValues(currentProgram));
        List<String> watched = new java.util.ArrayList<>(DECOMPILER);
        watched.add(CONST);
        for (String name : watched) {
            if (!opts.containsKey(name)) {
                throw new IllegalStateException("No existe el analizador «" + name + "»");
            }
        }
        for (String mode : modes) {
        switch (mode) {
            case "list":
                for (Map.Entry<String, String> e : opts.entrySet()) {
                    if (!e.getKey().contains(".")) {
                        println("analizador\t" + e.getValue() + "\t" + e.getKey());
                    }
                }
                break;
            case "skip-decompiler":
                for (String name : DECOMPILER) {
                    setAnalysisOption(currentProgram, name, "false");
                }
                break;
            case "like-ps4":
                setAnalysisOption(currentProgram, "Decompiler Switch Analysis", "true");
                setAnalysisOption(currentProgram, "Call Convention ID", "true");
                setAnalysisOption(currentProgram, "Decompiler Parameter ID", "false");
                break;
            case "only-switch":
                for (Map.Entry<String, String> e : opts.entrySet()) {
                    String v = e.getValue();
                    if (!e.getKey().contains(".") && ("true".equals(v) || "false".equals(v))) {
                        setAnalysisOption(currentProgram, e.getKey(), "false");
                    }
                }
                setAnalysisOption(currentProgram, "Decompiler Switch Analysis", "true");
                for (Map.Entry<String, String> e : getCurrentAnalysisOptionsAndValues(currentProgram).entrySet()) {
                    if (!e.getKey().contains(".") && "true".equals(e.getValue())) {
                        println("activo\t" + e.getKey());
                    }
                }
                break;
            case "no-const":
                setAnalysisOption(currentProgram, CONST, "false");
                break;
            default:
                throw new IllegalArgumentException("Modo desconocido: " + mode);
        }
        }
        Map<String, String> now = getCurrentAnalysisOptionsAndValues(currentProgram);
        for (String name : watched) {
            println("vigilado\t" + now.get(name) + "\t" + name);
        }
    }
}
