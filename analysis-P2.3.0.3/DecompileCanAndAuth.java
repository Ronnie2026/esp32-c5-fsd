// Decompiles the original CAN RX/TX engine (0x4815910c + callers/callees) and Auth/CAN route xrefs.
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;
import java.io.*;
import java.util.*;

public class DecompileCanAndAuth extends GhidraScript {
    private static final int MAX_FUNCTIONS = 30;

    private void addFunc(LinkedHashMap<Address, Function> map, Function f) {
        if (f != null && map.size() < MAX_FUNCTIONS) {
            map.putIfAbsent(f.getEntryPoint(), f);
        }
    }

    @Override
    public void run() throws Exception {
        var targets = new LinkedHashMap<String, Long>();
        targets.put("/auth/login", 0x4822c244L);
        targets.put("/auth/status", 0x4822c260L);
        targets.put("/api/auth/settings", 0x4822c284L);
        targets.put("/ota/authorize", 0x4822c21cL);
        targets.put("/ota/authorize/status", 0x4822c22cL);
        targets.put("/api/can-experiment/start", 0x48229d24L);
        targets.put("/api/can-experiment/validate", 0x48229d04L);
        targets.put("/torque_nag/status", 0x4822c2d8L);
        targets.put("/gateway/status", 0x4822c528L);
        targets.put("/rear_fog/runtime", 0x48229da8L);
        targets.put("/autopark/control", 0x4822c2acL);
        targets.put("/fsd_auto_start/master", 0x4822c428L);
        targets.put("/fsd_activation/config", 0x4822c3e4L);

        var functions = new LinkedHashMap<Address, Function>();
        try (var out = new PrintWriter(new File(getScriptArgs()[0]), "UTF-8")) {
            out.println("=== 1. XREFS TO AUTH / CAN ROUTES ===");
            for (var t : targets.entrySet()) {
                Address address = toAddr(t.getValue());
                out.printf("%n%s @ %s%n", t.getKey(), address);
                for (Reference reference : getReferencesTo(address)) {
                    Function f = getFunctionContaining(reference.getFromAddress());
                    out.printf("  xref from %s -> %s%n", reference.getFromAddress(),
                        f == null ? "(no function)" : f.getName() + " @ " + f.getEntryPoint());
                    addFunc(functions, f);
                }
            }

            Address canAddr = toAddr(0x4815910cL);
            Function canFunc = getFunctionContaining(canAddr);
            if (canFunc == null) {
                disassemble(canAddr);
                canFunc = createFunction(canAddr, null);
            }
            out.println("\n=== 2. CAN ENGINE 0x4815910c CALLERS & CALLEES ===");
            if (canFunc == null) {
                out.println("ERROR: No function at 0x4815910c");
            } else {
                out.printf("Root CAN function: %s @ %s%n", canFunc.getName(), canFunc.getEntryPoint());
                addFunc(functions, canFunc);

                var callers = canFunc.getCallingFunctions(monitor);
                out.println("Direct callers (" + callers.size() + "):");
                for (Function c : callers) {
                    out.printf("  caller: %s @ %s%n", c.getName(), c.getEntryPoint());
                    addFunc(functions, c);
                }

                var callees = canFunc.getCalledFunctions(monitor);
                out.println("Direct callees (" + callees.size() + "):");
                for (Function c : callees) {
                    out.printf("  callee: %s @ %s%n", c.getName(), c.getEntryPoint());
                    addFunc(functions, c);
                }
            }

            out.printf("%n=== 3. DECOMPILED FUNCTIONS (%d total, cap %d) ===%n", functions.size(), MAX_FUNCTIONS);
            var decompiler = new DecompInterface();
            try {
                decompiler.openProgram(currentProgram);
                for (Function f : functions.values()) {
                    out.printf("%n===== %s @ %s =====%n", f.getName(), f.getEntryPoint());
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
