// Cadena de llamadores de una o más direcciones. Uso: -postScript Callers.java <niveles> <dir>...
//@category Bloodborne

import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;

import java.util.HashSet;
import java.util.Set;

public class Callers extends GhidraScript {
    private final Set<Function> seen = new HashSet<>();

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        for (int i = 1; i < args.length; i++) {
            println("== " + args[i]);
            walk(args[i].replace("0x", ""), Integer.parseInt(args[0]), "  ");
        }
    }

    private void walk(String addr, int depth, String pad) {
        for (Reference r : getReferencesTo(toAddr(addr))) {
            Function f = getFunctionContaining(r.getFromAddress());
            println(pad + r.getFromAddress() + " " + r.getReferenceType() + " en " + (f == null ? "?" : f.getEntryPoint()));
            if (f != null && depth > 1 && seen.add(f)) {
                walk(f.getEntryPoint().toString(), depth - 1, pad + "  ");
            }
        }
    }
}
