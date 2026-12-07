// Decompiles the core FSD activation & DND state machine functions called by can_precheck_helper & config sync.
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import java.io.*;
import java.util.*;

public class DecompileFsdStateMachines extends GhidraScript {
    @Override
    public void run() throws Exception {
        var targets = new LinkedHashMap<String, Long>();
        targets.put("apply_cfg_inner_48137cd4", 0x48137cd4L);
        targets.put("read_runtime_cfg_48078498", 0x48078498L);
        targets.put("sync_cfg_to_tx_ctx_480f1dfa", 0x480f1dfaL);
        targets.put("fsd_sub_sm_1_48113b22", 0x48113b22L);
        targets.put("fsd_sub_sm_2_4807cbd2", 0x4807cbd2L);
        targets.put("fsd_sub_sm_3_48105200", 0x48105200L);
        targets.put("fsd_sub_sm_4_48105dc0", 0x48105dc0L);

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
