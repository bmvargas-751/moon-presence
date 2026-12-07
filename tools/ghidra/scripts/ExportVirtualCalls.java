// Llamadas virtuales y llamadas a imports de una lista de funciones, vistas por el decompilador.
//
// Para cada «call [[obj] + off](obj, ...)» escribe el desplazamiento en la vtable, el número de
// argumentos (sin contar obj) y el origen del objeto (por ejemplo «*(param_1+0x30)»: el campo
// 0x30 de this). Con eso se ve qué campos de una clase guardan un ID3D11DeviceContext: todas
// sus llamadas encajan en desplazamiento y número de argumentos con los métodos de la interfaz.
// Para las llamadas a imports (D3D11CreateDevice, CreateDXGIFactory…) escribe el origen de cada
// argumento: dónde se guardan el dispositivo y el contexto que devuelven.
//
// Uso (sobre un programa ya analizado):
//   tools/ghidra/headless.sh <carpeta> <proyecto> -process <programa> -noanalysis -readOnly \
//     -scriptPath tools/ghidra/scripts -postScript ExportVirtualCalls.java <direcciones.txt> <salida.tsv>
// direcciones.txt: una dirección de función por línea (hex). Salida FUERA del repo.
//@category Bloodborne

import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileOptions;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.pcode.HighFunction;
import ghidra.program.model.pcode.HighParam;
import ghidra.program.model.pcode.HighVariable;
import ghidra.program.model.pcode.PcodeOp;
import ghidra.program.model.pcode.PcodeOpAST;
import ghidra.program.model.pcode.Varnode;

import java.io.BufferedReader;
import java.io.BufferedWriter;
import java.io.File;
import java.io.FileOutputStream;
import java.io.FileReader;
import java.io.OutputStreamWriter;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.List;

public class ExportVirtualCalls extends GhidraScript {

    private HighFunction hf;

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length < 2) {
            printerr("Uso: ExportVirtualCalls.java <direcciones.txt> <salida.tsv>");
            return;
        }
        List<Function> funcs = new ArrayList<>();
        try (BufferedReader br = new BufferedReader(new FileReader(args[0]))) {
            String line;
            while ((line = br.readLine()) != null) {
                line = line.trim();
                if (line.isEmpty() || line.startsWith("#")) {
                    continue;
                }
                Address a = toAddr(line.startsWith("0x") ? line.substring(2) : line);
                Function f = a == null ? null : getFunctionAt(a);
                if (f != null) {
                    funcs.add(f);
                }
            }
        }
        DecompInterface ifc = new DecompInterface();
        ifc.setOptions(new DecompileOptions());
        ifc.toggleCCode(false);
        ifc.toggleSyntaxTree(true);
        ifc.setSimplificationStyle("decompile");
        ifc.openProgram(currentProgram);
        int done = 0;
        int failed = 0;
        int sites = 0;
        File out = new File(args[1]);
        try (PrintWriter pw = new PrintWriter(new BufferedWriter(
                new OutputStreamWriter(new FileOutputStream(out), "UTF-8"), 1 << 20))) {
            pw.println("funcion\tnombre\tsitio\ttipo\tdestino\targs\treceptor\torigen_args");
            for (Function f : funcs) {
                if (monitor.isCancelled()) {
                    break;
                }
                DecompileResults res = ifc.decompileFunction(f, 60, monitor);
                hf = res == null ? null : res.getHighFunction();
                if (hf == null) {
                    failed++;
                    continue;
                }
                Iterator<PcodeOpAST> it = hf.getPcodeOps();
                while (it.hasNext()) {
                    PcodeOpAST op = it.next();
                    if (op.getOpcode() == PcodeOp.CALLIND) {
                        String row = virtualCall(op);
                        if (row != null) {
                            pw.println(f.getEntryPoint() + "\t" + f.getName(true) + "\t" + op.getSeqnum().getTarget()
                                    + "\t" + row);
                            sites++;
                        }
                    } else if (op.getOpcode() == PcodeOp.CALL) {
                        Address t = op.getInput(0).getAddress();
                        Function callee = getFunctionAt(t);
                        if (callee != null && callee.isThunk()) {
                            callee = callee.getThunkedFunction(true);
                        }
                        if (callee != null && (callee.isExternal() || isStub(callee.getEntryPoint()))) {
                            StringBuilder sb = new StringBuilder();
                            for (int i = 1; i < op.getNumInputs(); i++) {
                                sb.append(i > 1 ? " | " : "").append(origin(op.getInput(i), 0));
                            }
                            pw.println(f.getEntryPoint() + "\t" + f.getName(true) + "\t" + op.getSeqnum().getTarget()
                                    + "\timport\t" + callee.getName() + "\t" + (op.getNumInputs() - 1) + "\t\t" + sb);
                            sites++;
                        }
                    }
                }
                done++;
                if (done % 500 == 0) {
                    println("decompiladas " + done + " de " + funcs.size());
                }
            }
        }
        ifc.dispose();
        println("funciones: " + done + " decompiladas, " + failed + " fallidas; sitios: " + sites);
    }

    private boolean isStub(Address a) {
        return currentProgram.getMemory().getBlock(a) != null
                && currentProgram.getMemory().getBlock(a).getName().equals(".extern_stubs");
    }

    private static Varnode strip(Varnode v) {
        for (int i = 0; i < 8 && v != null; i++) {
            PcodeOp d = v.getDef();
            if (d == null || d.getOpcode() != PcodeOp.CAST && d.getOpcode() != PcodeOp.COPY) {
                break;
            }
            if (d.getInput(0).isConstant()) {
                break;
            }
            v = d.getInput(0);
        }
        return v;
    }

    /** «vcall\t0xOFF\tNARGS\tORIGEN» si es una llamada por vtable con el objeto como primer argumento. */
    private String virtualCall(PcodeOp op) {
        Varnode target = strip(op.getInput(0));
        PcodeOp load = target.getDef();
        if (load == null || load.getOpcode() != PcodeOp.LOAD) {
            return null;
        }
        Varnode ptr = strip(load.getInput(1));
        long off = 0;
        PcodeOp add = ptr.getDef();
        Varnode vt = ptr;
        if (add != null && (add.getOpcode() == PcodeOp.INT_ADD || add.getOpcode() == PcodeOp.PTRSUB)
                && add.getInput(1).isConstant()) {
            off = add.getInput(1).getOffset();
            vt = strip(add.getInput(0));
        } else if (add != null && add.getOpcode() == PcodeOp.PTRADD && add.getInput(1).isConstant()
                && add.getInput(2).isConstant()) {
            off = add.getInput(1).getOffset() * add.getInput(2).getOffset();
            vt = strip(add.getInput(0));
        }
        PcodeOp vload = vt.getDef();
        if (vload == null || vload.getOpcode() != PcodeOp.LOAD) {
            return null;
        }
        Varnode obj = strip(vload.getInput(1));
        if (op.getNumInputs() < 2) {
            return null;
        }
        Varnode recv = strip(op.getInput(1));
        String same = recv.equals(obj) ? "" : "≠";  // receptor distinto del dueño de la vtable
        return "vcall" + same + "\t0x" + Long.toHexString(off) + "\t" + (op.getNumInputs() - 2) + "\t" + origin(obj, 0)
                + "\t";
    }

    /** Descripción corta y estable del origen de un valor: parámetro, campo, global o retorno. */
    private String origin(Varnode v, int depth) {
        v = strip(v);
        if (v == null) {
            return "?";
        }
        if (v.isConstant()) {
            return "0x" + Long.toHexString(v.getOffset());
        }
        if (v.isAddress()) {
            return "mem:" + v.getAddress();
        }
        HighVariable h = v.getHigh();
        if (v.isInput() || v.getDef() == null) {
            if (h instanceof HighParam) {
                return "param_" + (((HighParam) h).getSlot() + 1);
            }
            return v.isRegister() ? "reg:" + currentProgram.getRegister(v.getAddress(), v.getSize()) : "in";
        }
        if (depth >= 5) {
            return "…";
        }
        PcodeOp d = v.getDef();
        switch (d.getOpcode()) {
            case PcodeOp.LOAD:
                return "*(" + origin(d.getInput(1), depth + 1) + ")";
            case PcodeOp.INT_ADD:
            case PcodeOp.PTRSUB:
                if (d.getInput(0).isConstant() && d.getInput(0).getOffset() == 0 && d.getInput(1).isConstant()) {
                    return "mem:" + Long.toHexString(d.getInput(1).getOffset());  // dirección global
                }
                if (d.getInput(1).isConstant()) {
                    return origin(d.getInput(0), depth + 1) + "+0x" + Long.toHexString(d.getInput(1).getOffset());
                }
                return origin(d.getInput(0), depth + 1) + "+?";
            case PcodeOp.PTRADD:
                if (d.getInput(1).isConstant() && d.getInput(2).isConstant()) {
                    return origin(d.getInput(0), depth + 1) + "+0x"
                            + Long.toHexString(d.getInput(1).getOffset() * d.getInput(2).getOffset());
                }
                return origin(d.getInput(0), depth + 1) + "+?";
            case PcodeOp.CALL: {
                Function c = getFunctionAt(d.getInput(0).getAddress());
                return "ret(" + (c != null ? c.getName() : d.getInput(0).getAddress().toString()) + ")";
            }
            case PcodeOp.CALLIND:
                return "ret(indirecta)";
            case PcodeOp.MULTIEQUAL:
                return "phi";
            default:
                return d.getMnemonic().toLowerCase();
        }
    }
}
