// Deja sin bytes (no inicializados) los bloques de memoria que empiezan en las direcciones dadas,
// para que el análisis no entre en ellos. Las direcciones siguen existiendo, así que las
// referencias hacia ellos se conservan.
//
// Se usa con DS3 PC (DarkSoulsIII.exe ef5e07c5…498c): la segunda .text (0x144dbd000, 9 MB,
// entropía 7,5) y .bind (0x1456c1000, SteamStub, entropía 8,0). El .text principal salta a la
// segunda .text en 16.483 sitios, cada uno a un destino distinto (control con ventanas del mismo
// tamaño: 389-2.943). Ghidra seguía esos saltos y desensamblaba código cifrado u ofuscado: el
// analizador de constantes de x86 pasó más de 80 min ahí (en BB y DS3 PS4 tarda 4 min).
//
// Uso (-postScript al importar con -noanalysis, o -preScript):
//   ExcludeBlocks.java 0x144dbd000 0x1456c1000
//@category Bloodborne

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.mem.Memory;
import ghidra.program.model.mem.MemoryBlock;

public class ExcludeBlocks extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length == 0) {
            throw new IllegalArgumentException("Uso: ExcludeBlocks.java <inicio de bloque>...");
        }
        Memory mem = currentProgram.getMemory();
        for (String arg : args) {
            Address a = toAddr(arg.startsWith("0x") ? arg.substring(2) : arg);
            MemoryBlock b = mem.getBlock(a);
            if (b == null || !b.getStart().equals(a)) {
                throw new IllegalStateException("No hay un bloque que empiece en " + arg);
            }
            if (b.isInitialized()) {
                clearListing(b.getStart(), b.getEnd());
                b = mem.convertToUninitialized(b);
            }
            println("sin bytes\t" + b.getName() + "\t" + b.getStart() + "-" + b.getEnd()
                + "\t" + b.getSize() + " bytes");
        }
    }
}
