// Batch 2 decompilation: Auth (/auth/login, /auth/status), OTA authorize, coredump.bin, autopark, torque_nag, rear_fog, can-experiment.
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import java.io.*;
import java.util.*;

public class DecompileHandlersBatch2 extends GhidraScript {
    @Override
    public void run() throws Exception {
        var targets = new LinkedHashMap<String, Long>();
        targets.put("/auth/login", 0x480ac09aL);
        targets.put("/auth/status", 0x48085088L);
        targets.put("/ota/authorize", 0x480b79baL);
        targets.put("/coredump.bin", 0x480d3646L);
        targets.put("/autopark/status", 0x48150b1eL);
        targets.put("/autopark/control", 0x48156c24L);
        targets.put("/torque_nag/status", 0x480879a0L);
        targets.put("/rear_fog/runtime", 0x4814b73aL);
        targets.put("/api/can-experiment/start", 0x48135198L);
        targets.put("/api/can-experiment/source/confirm", 0x480a9ea8L);

        var functions = new LinkedHashMap<Address, Function>();
        try (var out = new PrintWriter(new File(getScriptArgs()[0]), "UTF-8")) {
            for (var entry : targets.entrySet()) {
                Address addr = toAddr(entry.getValue());
                Function f = getFunctionContaining(addr);
                if (f == null) {
                    disassemble(addr);
                    f = createFunction(addr, null);
                }
                if (f == null) {
                    out.printf("MISSING %s @ %s%n", entry.getKey(), addr);
                } else {
                    functions.putIfAbsent(f.getEntryPoint(), f);
                    out.printf("TARGET %s -> %s @ %s%n", entry.getKey(), f.getName(), f.getEntryPoint());
                }
            }

            var decompiler = new DecompInterface();
            try {
                decompiler.openProgram(currentProgram);
                for (var entry : targets.entrySet()) {
                    Address addr = toAddr(entry.getValue());
                    Function f = getFunctionContaining(addr);
                    if (f == null) continue;
                    out.printf("%n===== [%s] %s @ %s =====%n", entry.getKey(), f.getName(), f.getEntryPoint());
                    var result = decompiler.decompileFunction(f, 45, monitor);
                    out.println(result.decompileCompleted()
                        ? result.getDecompiledFunction().getC() : ("DECOMPILE_ERROR: " + result.getErrorMessage()));
                }
            } finally {
                decompiler.dispose();
            }
        }
    }
}
