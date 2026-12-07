import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;
import java.io.*;
import java.util.*;

public class DecompilePhase2Subsystems extends GhidraScript {
    private void addFuncAt(Map<Address, String> funcs, long addrVal, String label) {
        Address addr = toAddr(addrVal);
        Function f = getFunctionContaining(addr);
        if (f == null) { disassemble(addr); f = createFunction(addr, null); }
        if (f != null) { funcs.merge(f.getEntryPoint(), label, (a, b) -> a + ", " + b); }
    }

    private void addXrefsTo(Map<Address, String> funcs, long strVa, String label) {
        Address addr = toAddr(strVa);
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
        addFuncAt(funcs, 0x4811e5bcL, "lighting_fog_proc_4811e5bc");
        addFuncAt(funcs, 0x480f2e0eL, "autopark_gate_480f2e0e");
        addFuncAt(funcs, 0x480fca76L, "can_proc_5_helper_480fca76");
        addXrefsTo(funcs, 0x4822f95cL, "canbServiceMode");
        addXrefsTo(funcs, 0x48231e29L, "battery_preheat");
        addXrefsTo(funcs, 0x4822d0b8L, "canbServiceMode_cfg");

        try (var out = new PrintWriter(new File(getScriptArgs()[0]), "UTF-8")) {
            out.printf("Total unique functions: %d%n", funcs.size());
            var decompiler = new DecompInterface();
            try {
                decompiler.openProgram(currentProgram);
                for (var e : funcs.entrySet()) {
                    Function f = getFunctionAt(e.getKey());
                    if (f == null) continue;
                    out.printf("%n============================================================%n");
                    out.printf("FUNC %s @ %s [%s]%n", f.getName(), f.getEntryPoint(), e.getValue());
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
