// Decompiles CAN TX encoder/scheduler, gateway whitelist filter, and control action helpers.
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import java.io.*;
import java.util.*;

public class DecompileCanTxCore extends GhidraScript {
    @Override
    public void run() throws Exception {
        var targets = new LinkedHashMap<String, Long>();
        targets.put("can_tx_rewriter", 0x48074f78L);
        targets.put("can_tx_scheduler", 0x4807d7d4L);
        targets.put("can_gateway_filter", 0x4807c66aL);
        targets.put("can_0x273_action_a", 0x480c7882L);
        targets.put("can_0x273_action_b", 0x48107100L);
        targets.put("can_0x273_action_c", 0x4811667cL);
        targets.put("can_helper_3ee", 0x480fd3d8L);
        targets.put("can_helper_255", 0x480fcd0aL);
        targets.put("can_helper_346", 0x480fbd8aL);
        targets.put("can_tx_precheck", 0x4811d176L);

        try (var out = new PrintWriter(new File(getScriptArgs()[0]), "UTF-8")) {
            var decompiler = new DecompInterface();
            try {
                decompiler.openProgram(currentProgram);
                for (var entry : targets.entrySet()) {
                    Address addr = toAddr(entry.getValue());
                    Function f = getFunctionContaining(addr);
                    if (f == null) {
                        disassemble(addr);
                        f = createFunction(addr, null);
                    }
                    if (f == null) {
                        out.printf("MISSING %s @ %s%n", entry.getKey(), addr);
                        continue;
                    }
                    out.printf("%n===== [%s] %s @ %s =====%n", entry.getKey(), f.getName(), f.getEntryPoint());
                    var result = decompiler.decompileFunction(f, 60, monitor);
                    out.println(result.decompileCompleted()
                        ? result.getDecompiledFunction().getC() : ("DECOMPILE_ERROR: " + result.getErrorMessage()));
                }
            } finally {
                decompiler.dispose();
            }
        }
    }
}
