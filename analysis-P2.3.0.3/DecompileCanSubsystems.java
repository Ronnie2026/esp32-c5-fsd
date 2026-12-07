import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import java.io.*;
import java.util.*;

public class DecompileCanSubsystems extends GhidraScript {
    @Override
    public void run() throws Exception {
        var targets = new LinkedHashMap<String, Long>();
        targets.put("can_proc_1_4811f5c2", 0x4811f5c2L);
        targets.put("can_proc_2_480fddf0", 0x480fddf0L);
        targets.put("can_proc_3_4811002a", 0x4811002aL);
        targets.put("can_proc_4_4812760e", 0x4812760eL);
        targets.put("can_proc_5_48128e64", 0x48128e64L);
        targets.put("can_proc_6_480c9b2c", 0x480c9b2cL);

        try (var out = new PrintWriter(new File(getScriptArgs()[0]), "UTF-8")) {
            var decompiler = new DecompInterface();
            try {
                decompiler.openProgram(currentProgram);
                for (var entry : targets.entrySet()) {
                    Address addr = toAddr(entry.getValue());
                    Function f = getFunctionContaining(addr);
                    if (f == null) { disassemble(addr); f = createFunction(addr, null); }
                    if (f == null) { out.printf("MISSING %s%n", entry.getKey()); continue; }
                    out.printf("%n============================================================%n");
                    out.printf("FUNC [%s] %s @ %s%n", entry.getKey(), f.getName(), f.getEntryPoint());
                    out.printf("============================================================%n");
                    var res = decompiler.decompileFunction(f, 90, monitor);
                    out.println(res.decompileCompleted() ? res.getDecompiledFunction().getC() : res.getErrorMessage());
                }
            } finally {
                decompiler.dispose();
            }
        }
    }
}
