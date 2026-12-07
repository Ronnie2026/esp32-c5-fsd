// Decompiles the exact sub-functions called by can_tx_precheck (4811d176), tx_rewriter_caller_1 (4811d968), and fsd_auto_start_master (4813a79c).
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import java.io.*;
import java.util.*;

public class DecompileFsdSubtree extends GhidraScript {
    @Override
    public void run() throws Exception {
        var targets = new LinkedHashMap<String, Long>();
        targets.put("sync_config_48137dd6", 0x48137dd6L);
        targets.put("precheck_sub_480c7af2", 0x480c7af2L);
        targets.put("precheck_sub_4811c85c", 0x4811c85cL);
        targets.put("read_state_48078804", 0x48078804L);
        targets.put("read_state_48076e6c", 0x48076e6cL);
        targets.put("read_state_48068234", 0x48068234L);
        targets.put("read_state_48078498", 0x48078498L);
        targets.put("tx_notify_48079d06", 0x48079d06L);
        targets.put("tx_fallback_480ff862", 0x480ff862L);
        targets.put("dnd_apply_48138374", 0x48138374L);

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
                    out.printf("%n============================================================%n");
                    out.printf("FUNC [%s] %s @ %s%n", entry.getKey(), f.getName(), f.getEntryPoint());
                    out.printf("============================================================%n");
                    var result = decompiler.decompileFunction(f, 90, monitor);
                    out.println(result.decompileCompleted()
                        ? result.getDecompiledFunction().getC()
                        : ("DECOMPILE_ERROR: " + result.getErrorMessage()));
                }
            } finally {
                decompiler.dispose();
            }
        }
    }
}
