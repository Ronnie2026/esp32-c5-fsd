// Deep decompile of FSD activation, auto-start, V14 mode, DND scroll/torque state machines.
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import java.io.*;
import java.util.*;

public class DecompileFsdDndDeep extends GhidraScript {
    @Override
    public void run() throws Exception {
        var targets = new LinkedHashMap<String, Long>();
        targets.put("apply_features_runtime_48137dd6", 0x48137dd6L);
        targets.put("apply_features_persist_48138374", 0x48138374L);
        targets.put("rx_0x273_handler_4805803c", 0x4805803cL);
        targets.put("rx_das_torque_480c9b2c", 0x480c9b2cL);
        targets.put("tx_fallback_480ff862", 0x480ff862L);
        targets.put("v14_mode_persist_48142a3a", 0x48142a3aL);
        targets.put("v14_mode_apply_4816bf1c", 0x4816bf1cL);
        targets.put("assist_mode_post_48167ba6", 0x48167ba6L);
        targets.put("http_fsd_activation_480d7174", 0x480d7174L);
        targets.put("tx_action_mask_sync_48068234", 0x48068234L);
        targets.put("torque_status_snapshot_480c7882", 0x480c7882L);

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
