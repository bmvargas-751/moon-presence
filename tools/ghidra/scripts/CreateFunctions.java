// Crea una función en cada dirección de una lista (los inicios de .eh_frame_hdr que escribe
// ps4flat.py en <salida>.starts.txt). Se usa como -preScript al importar un ELF de PS4: el
// analizador de excepciones de GCC de Ghidra 12.2 no crea esas funciones (en DS3 PS4 quedaban
// 104.931 de 139.358 sin crear) y sin ellas faltan tres cuartas partes del código.
//
// Uso:
//   tools/ghidra/headless.sh <carpeta> <proyecto> -import X.flat.elf -overwrite \
//     -scriptPath tools/ghidra/scripts -preScript CreateFunctions.java X.flat.elf.starts.txt
//@category Bloodborne

import ghidra.app.cmd.disassemble.DisassembleCommand;
import ghidra.app.cmd.function.CreateFunctionCmd;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.address.AddressSet;

import java.io.BufferedReader;
import java.io.FileReader;

public class CreateFunctions extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length < 1) {
            printerr("Uso: CreateFunctions.java <starts.txt>");
            return;
        }
        AddressSet todo = new AddressSet();
        int listed = 0;
        try (BufferedReader br = new BufferedReader(new FileReader(args[0]))) {
            String line;
            while ((line = br.readLine()) != null) {
                line = line.trim();
                if (line.isEmpty() || line.startsWith("#")) {
                    continue;
                }
                Address a = toAddr(line.startsWith("0x") ? line.substring(2) : line);
                if (a != null && currentProgram.getMemory().contains(a)) {
                    listed++;
                    if (getFunctionAt(a) == null) {
                        todo.add(a);
                    }
                }
            }
        }
        println("inicios en la lista: " + listed + "; sin función: " + todo.getNumAddresses());
        new DisassembleCommand(todo, null, true).applyTo(currentProgram, monitor);
        new CreateFunctionCmd(todo).applyTo(currentProgram, monitor);
        int created = 0;
        for (Address a : todo.getAddresses(true)) {
            if (getFunctionAt(a) != null) {
                created++;
            }
        }
        println("funciones creadas: " + created + " de " + todo.getNumAddresses());
    }
}
