// Decompiles FSD activation, auto-start, V14 mode, DND/torque-nag, and action_mask callers via XREF & explicit targets.
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;
import java.io.*;
import java.util.*;

public class DecompileFsdActivationAndDnd extends GhidraScript {
    private void addFuncAt(Map<Address, String> funcs, long addrVal, String label) {
        Address addr = toAddr(addrVal);
        Function f = getFunctionContaining(addr);
        if (f == null) {
            disassemble(addr);
            f = createFunction(addr, null);
        }
        if (f != null) {
            funcs.merge(f.getEntryPoint(), label, (a, b) -> a + ", " + b);
        } else {
            println("WARN: no function at " + label + " @ " + addr);
        }
    }

    private void addXrefsTo(Map<Address, String> funcs, long strVa, String label) {
        Address addr = toAddr(strVa);
        Reference[] refs = getReferencesTo(addr);
        for (Reference r : refs) {
            Address from = r.getFromAddress();
            Function f = getFunctionContaining(from);
            if (f != null) {
                funcs.merge(f.getEntryPoint(), "xref:" + label + "@" + from, (a, b) -> a + ", " + b);
            }
        }
    }

    @Override
    public void run() throws Exception {
        Map<Address, String> funcs = new LinkedHashMap<>();

        // 1. Explicit core state-machine & HTTP handlers
        addFuncAt(funcs, 0x4811dab0L, "tx_rewriter_caller_1");
        addFuncAt(funcs, 0x4811e43aL, "tx_rewriter_caller_2");
        addFuncAt(funcs, 0x4815d8baL, "can_rt_main");
        addFuncAt(funcs, 0x4815910cL, "can_rx_dispatch");
        addFuncAt(funcs, 0x480d7174L, "http_fsd_activation_config");
        addFuncAt(funcs, 0x4813a79cL, "http_fsd_auto_start_master");
        addFuncAt(funcs, 0x4816c4a2L, "http_v14_activation_mode");
        addFuncAt(funcs, 0x4816812eL, "http_assist_mode_config");
        addFuncAt(funcs, 0x480879a0L, "http_torque_nag_status");
        addFuncAt(funcs, 0x480589ecL, "das_gear_helper_480589ec");

        // 2. String XREFs in .rodata
        addXrefsTo(funcs, 0x482327f4L, "fsd.enabled");
        addXrefsTo(funcs, 0x48227dc8L, "fsd.auto_start");
        addXrefsTo(funcs, 0x48227db8L, "fsd.park_start");
        addXrefsTo(funcs, 0x482328f0L, "fsd.steady");
        addXrefsTo(funcs, 0x48227ec0L, "fsd.protection");
        addXrefsTo(funcs, 0x48227eb0L, "fsd.insurance");
        addXrefsTo(funcs, 0x48232a28L, "fsd.enhanced_ap");
        addXrefsTo(funcs, 0x482286d0L, "dndScrollEnabled");
        addXrefsTo(funcs, 0x4822d29cL, "dndScrollMode");
        addXrefsTo(funcs, 0x482256f8L, "handsOn");
        addXrefsTo(funcs, 0x48225d54L, "fsdAutoStart");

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
