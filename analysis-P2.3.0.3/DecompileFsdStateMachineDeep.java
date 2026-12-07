// Deep decompile of FSD state machine (0x4811c85c, 0x480c7af2, 0x48078498, 0x480597b6) and torque_nag writers.
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;
import java.io.*;
import java.util.*;

public class DecompileFsdStateMachineDeep extends GhidraScript {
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

    private void addXrefsTo(Map<Address, String> funcs, long dataVa, String label) {
        Address addr = toAddr(dataVa);
        for (Reference r : getReferencesTo(addr)) {
            Function f = getFunctionContaining(r.getFromAddress());
            if (f != null) {
                funcs.merge(f.getEntryPoint(), "xref:" + label + "@" + r.getFromAddress(), (a, b) -> a + ", " + b);
            }
        }
    }

    @Override
    public void run() throws Exception {
        Map<Address, String> funcs = new LinkedHashMap<>();
        addFuncAt(funcs, 0x4811c85cL, "fsd_sm_4811c85c");
        addFuncAt(funcs, 0x480c7af2L, "fsd_sm_480c7af2");
        addFuncAt(funcs, 0x48078498L, "can_state_48078498");
        addFuncAt(funcs, 0x480597b6L, "can_bus_check_480597b6");
        addFuncAt(funcs, 0x48079d06L, "fsd_epoch_cb_48079d06");

        // XREFs to torque_nag global 0x4ff66328 and nearby 0x4ff66060
        addXrefsTo(funcs, 0x4ff66328L, "torque_nag_state");
        addXrefsTo(funcs, 0x4ff66060L, "torque_nag_mutex");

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
