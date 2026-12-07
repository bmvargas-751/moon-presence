// Decompila una lista de funciones a una carpeta FUERA del repo (es código del juego).
//
// Uso (sobre un programa ya analizado):
//   tools/ghidra/headless.sh <carpeta> <proyecto> -process <programa> -noanalysis -readOnly \
//     -scriptPath tools/ghidra/scripts -postScript Decompile.java <carpeta_salida> <dir|dir+N>...
// «dir» en hex; «dir+N» añade las funciones que llama, hasta N niveles. Un argumento @archivo lee las direcciones de ahí.
//@category Bloodborne

import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

public class Decompile extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        File out = new File(args[0]);
        out.mkdirs();
        List<String> wanted = new ArrayList<>();
        for (int i = 1; i < args.length; i++) {
            if (args[i].startsWith("@")) {
                wanted.addAll(Files.readAllLines(new File(args[i].substring(1)).toPath()));
            } else {
                wanted.add(args[i]);
            }
        }
        Set<Function> funcs = new LinkedHashSet<>();
        for (String w : wanted) {
            if (w.isBlank()) {
                continue;
            }
            String[] p = w.trim().replace("0x", "").split("\\+");
            Address a = toAddr(p[0]);
            Function f = getFunctionContaining(a);
            if (f == null) {
                println("sin función en " + w);
                continue;
            }
            add(funcs, f, p.length > 1 ? Integer.parseInt(p[1]) : 0);
        }
        DecompInterface ifc = new DecompInterface();
        ifc.openProgram(currentProgram);
        for (Function f : funcs) {
            DecompileResults r = ifc.decompileFunction(f, 90, monitor);
            String text = r.getDecompiledFunction() == null ? "// " + r.getErrorMessage() : r.getDecompiledFunction().getC();
            Files.write(new File(out, f.getEntryPoint() + ".c").toPath(), text.getBytes(StandardCharsets.UTF_8));
        }
        println("decompiladas " + funcs.size());
    }

    private void add(Set<Function> set, Function f, int depth) {
        if (f.isExternal() || f.isThunk() || !set.add(f) && depth == 0) {
            return;
        }
        if (depth > 0) {
            for (Function c : f.getCalledFunctions(monitor)) {
                add(set, c, depth - 1);
            }
        }
    }
}
