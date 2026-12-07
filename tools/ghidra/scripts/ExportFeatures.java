// Exporta rasgos de cada función y las vtables de un programa ya analizado (solo metadatos).
// Sirve para DS3 PC (PE con RTTI de MSVC) y para los ELF de PS4 convertidos con ps4flat.py.
//
// Uso (sin ventana, sobre un programa ya analizado):
//   tools/ghidra/headless.sh <carpeta> <proyecto> -process <programa> -noanalysis \
//     -scriptPath tools/ghidra/scripts -postScript ExportFeatures.java <carpeta_salida>
//
// Salida (FUERA del repo: lleva direcciones y cadenas del juego):
//   functions.tsv  dirección, nombre, tamaño, llamadas directas, imports llamados,
//                  desplazamientos de las llamadas indirectas «call [reg+disp]», cadenas usadas
//   vtables.tsv    clase (o vt_<dirección> si no hay RTTI), dirección, ranura, destino
//   program.txt    nombre, hash del archivo importado, bloques de memoria
//
// Vtables: en PC, las etiquetas «vftable» que crea el analizador de RTTI de Ghidra. En PS4
// (sin RTTI), las tablas de la ABI Itanium: dos qwords (offset_to_top <= 0, typeinfo = 0) y
// detrás punteros a inicios de función; además, alguna instrucción tiene que referenciar la
// dirección de la primera ranura (los constructores hacen «lea rax, [vtable+0x10]»).
//@category Bloodborne

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.address.AddressSetView;
import ghidra.program.model.lang.Register;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionManager;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.Listing;
import ghidra.program.model.mem.Memory;
import ghidra.program.model.mem.MemoryBlock;
import ghidra.program.model.scalar.Scalar;
import ghidra.program.model.symbol.ExternalReference;
import ghidra.program.model.symbol.FlowType;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.symbol.ReferenceManager;
import ghidra.program.model.symbol.Symbol;
import ghidra.program.model.symbol.SymbolIterator;

import java.io.BufferedWriter;
import java.io.File;
import java.io.FileOutputStream;
import java.io.OutputStreamWriter;
import java.io.PrintWriter;
import java.util.LinkedHashSet;
import java.util.Set;
import java.util.TreeSet;

public class ExportFeatures extends GhidraScript {

    private Memory mem;
    private FunctionManager fm;
    private ReferenceManager rm;
    private Listing listing;

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length < 1) {
            printerr("Falta la carpeta de salida");
            return;
        }
        File out = new File(args[0]);
        out.mkdirs();
        mem = currentProgram.getMemory();
        fm = currentProgram.getFunctionManager();
        rm = currentProgram.getReferenceManager();
        listing = currentProgram.getListing();

        try (PrintWriter pw = writer(new File(out, "program.txt"))) {
            pw.println("programa\t" + currentProgram.getName());
            pw.println("sha256\t" + currentProgram.getExecutableSHA256());
            pw.println("formato\t" + currentProgram.getExecutableFormat());
            pw.println("lenguaje\t" + currentProgram.getLanguageID() + " / " + currentProgram.getCompilerSpec().getCompilerSpecID());
            pw.println("funciones\t" + fm.getFunctionCount());
            for (MemoryBlock b : mem.getBlocks()) {
                pw.println("bloque\t" + b.getName() + "\t" + b.getStart() + "\t" + b.getSize() + "\t"
                        + (b.isRead() ? "r" : "-") + (b.isWrite() ? "w" : "-") + (b.isExecute() ? "x" : "-"));
            }
        }
        exportFunctions(new File(out, "functions.tsv"));
        int n = exportRttiVtables(new File(out, "vtables.tsv"));
        if (n == 0) {
            n = exportItaniumVtables(new File(out, "vtables.tsv"));
        }
        println("vtables exportadas: " + n);
    }

    private static PrintWriter writer(File f) throws Exception {
        return new PrintWriter(new BufferedWriter(new OutputStreamWriter(new FileOutputStream(f), "UTF-8"), 1 << 20));
    }

    // Códigos de operación de los paquetes PM4 de tipo 3 de GCN (documentación pública de AMD y Mesa).
    private static final java.util.Map<Integer, String> PM4 = new java.util.HashMap<>();
    static {
        Object[][] t = {{0x10, "NOP"}, {0x11, "SET_BASE"}, {0x12, "CLEAR_STATE"}, {0x13, "INDEX_BUFFER_SIZE"},
            {0x15, "DISPATCH_DIRECT"}, {0x16, "DISPATCH_INDIRECT"}, {0x1D, "ATOMIC_GDS"}, {0x1F, "OCCLUSION_QUERY"},
            {0x20, "SET_PREDICATION"}, {0x21, "REG_RMW"}, {0x22, "COND_EXEC"}, {0x23, "PRED_EXEC"},
            {0x24, "DRAW_INDIRECT"}, {0x25, "DRAW_INDEX_INDIRECT"}, {0x26, "INDEX_BASE"}, {0x27, "DRAW_INDEX_2"},
            {0x28, "CONTEXT_CONTROL"}, {0x2A, "INDEX_TYPE"}, {0x2C, "DRAW_INDIRECT_MULTI"}, {0x2D, "DRAW_INDEX_AUTO"},
            {0x2F, "NUM_INSTANCES"}, {0x30, "DRAW_INDEX_MULTI_AUTO"}, {0x33, "INDIRECT_BUFFER_CONST"},
            {0x34, "STRMOUT_BUFFER_UPDATE"}, {0x35, "DRAW_INDEX_OFFSET_2"}, {0x37, "WRITE_DATA"},
            {0x38, "DRAW_INDEX_INDIRECT_MULTI"}, {0x39, "MEM_SEMAPHORE"}, {0x3C, "WAIT_REG_MEM"},
            {0x3F, "INDIRECT_BUFFER"}, {0x40, "COPY_DATA"}, {0x42, "PFP_SYNC_ME"}, {0x43, "SURFACE_SYNC"},
            {0x45, "COND_WRITE"}, {0x46, "EVENT_WRITE"}, {0x47, "EVENT_WRITE_EOP"}, {0x48, "EVENT_WRITE_EOS"},
            {0x49, "RELEASE_MEM"}, {0x4A, "PREAMBLE_CNTL"}, {0x50, "DMA_DATA"}, {0x58, "ACQUIRE_MEM"},
            {0x59, "REWIND"}, {0x5E, "LOAD_UCONFIG_REG"}, {0x5F, "LOAD_SH_REG"}, {0x60, "LOAD_CONFIG_REG"},
            {0x61, "LOAD_CONTEXT_REG"}, {0x68, "SET_CONFIG_REG"}, {0x69, "SET_CONTEXT_REG"},
            {0x73, "SET_CONTEXT_REG_INDIRECT"}, {0x76, "SET_SH_REG"}, {0x77, "SET_SH_REG_OFFSET"},
            {0x78, "SET_QUEUE_REG"}, {0x79, "SET_UCONFIG_REG"}, {0x7D, "SCRATCH_RAM_WRITE"},
            {0x7E, "SCRATCH_RAM_READ"}, {0x80, "LOAD_CONST_RAM"}, {0x81, "WRITE_CONST_RAM"},
            {0x83, "DUMP_CONST_RAM"}, {0x84, "INCREMENT_CE_COUNTER"}, {0x85, "INCREMENT_DE_COUNTER"},
            {0x86, "WAIT_ON_CE_COUNTER"}, {0x88, "WAIT_ON_DE_COUNTER_DIFF"}, {0x8B, "SWITCH_BUFFER"}};
        for (Object[] e : t) {
            PM4.put((Integer) e[0], (String) e[1]);
        }
    }

    /** Nombre del paquete si v es una cabecera PM4 de tipo 3 (bits 31-30 = 3, opcode conocido, flags <= 3). */
    private static String pm4Opcode(long v) {
        if (v < 0xC0000000L || v > 0xFFFFFFFFL) {
            return null;
        }
        int op = (int) ((v >> 8) & 0xff);
        int flags = (int) (v & 0xff);
        int count = (int) ((v >> 16) & 0x3fff);
        if (flags > 3 || count > 0x400 || !PM4.containsKey(op)) {
            return null;
        }
        return PM4.get(op);
    }

    private static long fnv(long h, String s) {
        for (int i = 0; i < s.length(); i++) {
            h ^= s.charAt(i);
            h *= 0x100000001b3L;
        }
        h ^= '\n';
        return h * 0x100000001b3L;
    }

    private static String clean(String s) {
        StringBuilder sb = new StringBuilder();
        for (char c : s.toCharArray()) {
            if (c == '\t' || c == '\n' || c == '\r' || c == '|') {
                sb.append(' ');
            } else {
                sb.append(c);
            }
        }
        return sb.toString();
    }

    /** Nombre del import si `target` es un import (PE: IAT/thunk externo; PS4: hueco en .extern_stubs). */
    private String importName(Address target) {
        if (target == null) {
            return null;
        }
        if (target.isExternalAddress()) {
            Symbol s = currentProgram.getSymbolTable().getPrimarySymbol(target);
            return s != null ? s.getName() : target.toString();
        }
        MemoryBlock b = mem.getBlock(target);
        Function f = fm.getFunctionAt(target);
        if (f != null) {
            if (f.isExternal()) {
                return f.getName();
            }
            if (f.isThunk()) {
                Function t = f.getThunkedFunction(true);
                if (t != null && (t.isExternal() || isStub(t.getEntryPoint()))) {
                    return t.getName();
                }
            }
            if (b != null && b.getName().equals(".extern_stubs")) {
                return f.getName();
            }
        }
        if (b != null && b.getName().equals(".extern_stubs")) {
            Symbol s = currentProgram.getSymbolTable().getPrimarySymbol(target);
            return s != null ? s.getName() : null;
        }
        for (Reference r : rm.getReferencesFrom(target)) {  // puntero de la IAT
            if (r instanceof ExternalReference) {
                return ((ExternalReference) r).getLabel();
            }
        }
        return null;
    }

    private boolean isStub(Address a) {
        MemoryBlock b = mem.getBlock(a);
        return b != null && b.getName().equals(".extern_stubs");
    }

    /** Cadena C (ASCII o UTF-16LE) de al menos 4 caracteres en `a`, o null. */
    private String readString(Address a) {
        MemoryBlock b = mem.getBlock(a);
        if (b == null || !b.isInitialized() || b.isExecute() && !b.getName().equals(".text")) {
            return null;
        }
        byte[] buf = new byte[512];
        int n;
        try {
            n = mem.getBytes(a, buf);
        } catch (Exception e) {
            return null;
        }
        StringBuilder sb = new StringBuilder();
        int i = 0;
        for (; i < n && buf[i] != 0; i++) {
            int c = buf[i] & 0xff;
            if (c < 0x20 && c != '\t' && c != '\n' || c > 0x7e) {
                sb = null;
                break;
            }
            sb.append((char) c);
        }
        if (sb != null && sb.length() >= 4) {
            return sb.toString();  // también una cadena larga que no acaba dentro del búfer
        }
        // UTF-16LE: como mínimo la mitad de los caracteres en el rango ASCII/Latin-1. Así un
        // texto ASCII leído de dos en dos bytes (que da ideogramas) no pasa por cadena ancha.
        sb = new StringBuilder();
        int low = 0;
        for (i = 0; i + 1 < n; i += 2) {
            int c = (buf[i] & 0xff) | ((buf[i + 1] & 0xff) << 8);
            if (c == 0) {
                break;
            }
            if (c < 0x20 && c != '\t' && c != '\n' || c > 0x7e && c < 0xa0 || c >= 0xd800 && c < 0xe000) {
                return null;
            }
            if (c < 0x100) {
                low++;
            }
            sb.append((char) c);
        }
        return sb.length() >= 4 && 2 * low >= sb.length() ? "u:" + sb : null;
    }

    private void exportFunctions(File f) throws Exception {
        int count = 0;
        try (PrintWriter pw = writer(f)) {
            pw.println("addr\tname\tsize\tninstr\tshape\tloose\tcallees\timports\tvcalls\tstrings\tpm4");
            for (Function fn : fm.getFunctions(true)) {
                if (monitor.isCancelled()) {
                    break;
                }
                if (fn.isExternal() || isStub(fn.getEntryPoint())) {
                    continue;
                }
                AddressSetView body = fn.getBody();
                Set<String> callees = new LinkedHashSet<>();
                Set<String> imports = new TreeSet<>();
                Set<String> vcalls = new TreeSet<>();
                Set<String> strings = new LinkedHashSet<>();
                // Huellas: «shape» = mnemónicos + registros + constantes pequeñas; «loose» = solo mnemónicos.
                // Las direcciones nunca entran: la misma función en otra build da la misma huella.
                long shape = 0xcbf29ce484222325L;
                long loose = 0xcbf29ce484222325L;
                int ninstr = 0;
                Set<String> pm4 = new TreeSet<>();  // cabeceras de paquetes PM4 escritas como constantes
                for (Instruction ins : listing.getInstructions(body, true)) {
                    FlowType ft = ins.getFlowType();
                    String mn = ins.getMnemonicString();
                    loose = fnv(loose, mn);
                    StringBuilder ops = new StringBuilder(mn);
                    for (int i = 0; i < ins.getNumOperands(); i++) {
                        ops.append(i == 0 ? ' ' : ',');
                        for (Object o : ins.getOpObjects(i)) {
                            if (o instanceof Register) {
                                ops.append(((Register) o).getName()).append(':');
                            } else if (o instanceof Scalar) {
                                long v = ((Scalar) o).getSignedValue();
                                ops.append(Math.abs(v) < 0x1000 ? Long.toHexString(v) : "#").append(':');
                                String op = pm4Opcode(((Scalar) o).getUnsignedValue());
                                if (op != null) {
                                    pm4.add(op);
                                }
                            } else {
                                ops.append("@:");
                            }
                        }
                    }
                    shape = fnv(shape, ops.toString());
                    ninstr++;
                    Reference[] refs = ins.getReferencesFrom();
                    // Un salto que sale del cuerpo de la función es una llamada de cola: cuenta como llamada.
                    if (ft.isCall() || ft.isJump()) {
                        boolean done = false;
                        for (Reference r : refs) {
                            Address to = r.getToAddress();
                            if (ft.isJump() && to != null && body.contains(to)) {
                                continue;
                            }
                            String imp = importName(to);
                            if (imp != null) {
                                imports.add(imp);
                                done = true;
                            } else if ((r.getReferenceType().isCall() || ft.isJump() && r.getReferenceType().isFlow())
                                    && fm.getFunctionAt(to) != null) {
                                callees.add(to.toString());
                                done = true;
                            }
                        }
                        if (!done && ft.isCall() && ft.isComputed() && ins.getNumOperands() > 0) {
                            Object[] objs = ins.getOpObjects(0);
                            boolean hasReg = false;
                            boolean rip = false;
                            long disp = 0;
                            for (Object o : objs) {
                                if (o instanceof Register) {
                                    hasReg = true;
                                    if (((Register) o).getName().equalsIgnoreCase("RIP")) {
                                        rip = true;
                                    }
                                } else if (o instanceof Scalar) {
                                    disp = ((Scalar) o).getSignedValue();
                                }
                            }
                            String rep = ins.getDefaultOperandRepresentation(0);
                            if (hasReg && !rip && rep.contains("[")) {
                                vcalls.add(String.format("0x%x", disp));
                            }
                        }
                    }
                    for (Reference r : refs) {
                        if (!r.getReferenceType().isData() || r.isExternalReference()) {
                            continue;
                        }
                        String s = readString(r.getToAddress());
                        if (s != null && strings.size() < 40) {
                            strings.add(clean(s.length() > 160 ? s.substring(0, 160) : s));
                        }
                    }
                }
                pw.println(fn.getEntryPoint() + "\t" + clean(fn.getName(true)) + "\t" + body.getNumAddresses() + "\t"
                        + ninstr + "\t" + Long.toHexString(shape) + "\t" + Long.toHexString(loose) + "\t"
                        + String.join(",", callees) + "\t" + String.join(",", imports) + "\t"
                        + String.join(",", vcalls) + "\t" + String.join("|", strings) + "\t" + String.join(",", pm4));
                count++;
            }
        }
        println("funciones exportadas: " + count);
    }

    private boolean isFunctionStart(Address a) {
        return a != null && fm.getFunctionAt(a) != null;
    }

    private Address readPointer(Address a) {
        try {
            long v = mem.getLong(a);
            return currentProgram.getAddressFactory().getDefaultAddressSpace().getAddress(v);
        } catch (Exception e) {
            return null;
        }
    }

    private int exportRttiVtables(File f) throws Exception {
        int n = 0;
        SymbolIterator it = currentProgram.getSymbolTable().getAllSymbols(true);
        try (PrintWriter pw = writer(f)) {
            pw.println("clase\tetiqueta\tvtable\tranura\tdestino\tdestino_nombre");
            while (it.hasNext() && !monitor.isCancelled()) {
                Symbol s = it.next();
                if (!s.getName().startsWith("vftable") || s.isExternal()) {
                    continue;
                }
                Address vt = s.getAddress();
                String cls = s.getParentNamespace().getName(true);
                for (int slot = 0; slot < 4096; slot++) {
                    Address slotAddr = vt.add(8L * slot);
                    if (slot > 0 && currentProgram.getSymbolTable().getPrimarySymbol(slotAddr) != null
                            && !currentProgram.getSymbolTable().getPrimarySymbol(slotAddr).isDynamic()) {
                        break;
                    }
                    Address t = readPointer(slotAddr);
                    MemoryBlock b = t == null ? null : mem.getBlock(t);
                    if (b == null || !b.isExecute()) {
                        break;
                    }
                    Function tf = fm.getFunctionAt(t);
                    pw.println(clean(cls) + "\t" + clean(s.getName()) + "\t" + vt + "\t" + slot + "\t" + t + "\t"
                            + (tf != null ? clean(tf.getName(true)) : ""));
                }
                n++;
            }
        }
        return n;
    }

    private int exportItaniumVtables(File f) throws Exception {
        int n = 0;
        try (PrintWriter pw = writer(f)) {
            pw.println("clase\tetiqueta\tvtable\tranura\tdestino\tdestino_nombre");
            for (MemoryBlock b : mem.getBlocks()) {
                if (!b.isInitialized() || b.isExecute() || b.getName().startsWith(".eh_frame")) {
                    continue;
                }
                Address a = b.getStart();
                Address end = b.getEnd();
                while (a.add(24).compareTo(end) <= 0 && !monitor.isCancelled()) {
                    long top;
                    long ti;
                    try {
                        top = mem.getLong(a);
                        ti = mem.getLong(a.add(8));
                    } catch (Exception e) {
                        break;
                    }
                    Address first = a.add(16);
                    if (top <= 0 && top > -0x100000 && ti == 0 && isFunctionStart(readPointer(first))
                            && rm.getReferenceCountTo(first) > 0) {
                        int slot = 0;
                        while (first.add(8L * slot).add(8).compareTo(end) <= 0) {
                            Address sa = first.add(8L * slot);
                            if (slot > 0 && rm.getReferenceCountTo(sa) > 0) {
                                break;  // empieza otra vtable (o una secundaria de la misma clase)
                            }
                            Address t = readPointer(sa);
                            if (!isFunctionStart(t)) {
                                break;
                            }
                            Function tf = fm.getFunctionAt(t);
                            pw.println("vt_" + first + "\toffset_to_top=" + top + "\t" + first + "\t" + slot + "\t" + t
                                    + "\t" + clean(tf.getName(true)));
                            slot++;
                        }
                        n++;
                        a = first.add(8L * Math.max(slot, 1));
                    } else {
                        a = a.add(8);
                    }
                }
            }
        }
        return n;
    }
}
