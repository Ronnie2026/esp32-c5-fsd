// Reports cross-references and decompiled functions for the dashboard version trace.
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;
import java.io.*;
import java.util.*;

public class TraceDashboardVersion extends GhidraScript {
    @Override
    public void run() throws Exception {
        var targets = new LinkedHashMap<String, Long>();
        targets.put("route /status_fast", 0x4822c2c8L);
        targets.put("JSON firmwareVersion", 0x482256a4L);
        targets.put("version literal", 0x482591c0L);
        var functions = new LinkedHashMap<Address, Function>();
        try (var out = new PrintWriter(new File(getScriptArgs()[0]), "UTF-8")) {
            for (var block : currentProgram.getMemory().getBlocks()) {
                out.printf("BLOCK %s %s %s%n", block.getName(), block.getStart(), block.getEnd());
            }
            for (var t : targets.entrySet()) {
                Address address = toAddr(t.getValue());
                out.printf("%n%s @ %s%n", t.getKey(), address);
                for (Reference reference : getReferencesTo(address)) {
                    Function f = getFunctionContaining(reference.getFromAddress());
                    out.printf("  xref from %s -> %s%n", reference.getFromAddress(),
                        f == null ? "(no function)" : f.getEntryPoint());
                }
            }
            long[] addresses = {0x480a6b36L, 0x480825faL, 0x480864eeL,
                0x48045368L, 0x480a3560L, 0x480d3ab0L};
            for (long value : addresses) {
                Address address = toAddr(value);
                Function f = getFunctionContaining(address);
                if (f == null && (value == 0x480864eeL || value == 0x480825faL)) {
                    disassemble(address);
                    f = createFunction(address, null);
                }
                if (f == null) {
                    out.println("No function at " + address);
                } else {
                    functions.put(f.getEntryPoint(), f);
                    out.printf("Anchor %s is in %s%n", address, f.getEntryPoint());
                }
            }
            var decompiler = new DecompInterface();
            try {
                decompiler.openProgram(currentProgram);
                for (Function f : functions.values()) {
                    out.printf("%n===== %s @ %s =====%n", f.getName(), f.getEntryPoint());
                    var result = decompiler.decompileFunction(f, 45, monitor);
                    out.println(result.decompileCompleted()
                        ? result.getDecompiledFunction().getC() : result.getErrorMessage());
                }
            } finally {
                decompiler.dispose();
            }
        }
    }
}
