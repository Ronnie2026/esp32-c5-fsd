// Deep decompile for FSD activation config-to-CAN sync (0x48137dd6), precheck helpers, and DND/torque state machine.
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;
import java.io.*;
import java.util.*;

public class DecompileFsdAndDndDeep extends GhidraScript {
    private void addFuncAt(Map<Address, String> funcs, long addrVal, String label) {
        Address addr = toAddr(addrVal);
        Function f = getFunctionContaining(addr);
        if (f == null) {
            disassemble(addr);
            f = createFunction(addr, null);
        }
        if (f != null) {
            funcs.merge(f.getEntryPoint(), label, (a, b) -> a + ", " + b);
        }
    }

    private void addXrefsTo(Map<Address, String> funcs, long targetVa, String label) {
        Address addr = toAddr(targetVa);
        Reference[] refs = getReferencesTo(addr);
        for (Reference r : refs) {
            Function f = getFunctionContaining(r.getFromAddress());
            if (f != null) {
                funcs.merge(f.getEntryPoint(), "xref:" + label + "@" + r.getFromAddress(), (a, b) -> a + ", " + b);
            }
        }
    }

    @Override
    public void run() throws Exception {
        Map<Address, String> funcs = new LinkedHashMap<>();

        addFuncAt(funcs, 0x48137dd6L, "apply_feature_cfg_to_can_48137dd6");
        addFuncAt(funcs, 0x48068234L, "can_ctrl_inhibit_check_48068234");
        addFuncAt(funcs, 0x480ff862L, "can_ctrl_fallback_480ff862");
        addFuncAt(funcs, 0x4811c85cL, "can_precheck_helper_4811c85c");
        addFuncAt(funcs, 0x480c7af2L, "can_precheck_init_480c7af2");
        addFuncAt(funcs, 0x48167ba6L, "http_assist_mode_post_48167ba6");
        addFuncAt(funcs, 0x4815738aL, "can_rt_service_4815738a");

        // XREFs to torque/DND status struct 0x4ff66328 and feature config 0x4ff66090
        addXrefsTo(funcs, 0x4ff66328L, "torque_dnd_status_4ff66328");
        addXrefsTo(funcs, 0x48137dd6L, "callers_of_48137dd6");

        try (var out = new PrintWriter(new File(getScriptArgs()[0]), "UTF-8")) {
            out.printf("Total unique functions found: %d%n", funcs.size());
            var decompiler = new DecompInterface();
            try {
                decompiler.openProgram(currentProgram);
                for (var entry : funcs.entrySet()) {
                    Function f = getFunctionAt(entry.getKey());
                    if (f == null) continue;
                    out.printf("%n============================================================%n");
                    out.printf("FUNC %s @ %s  [%s]%n", f.getName(), f.getEntryPoint(), entry.getValue());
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
