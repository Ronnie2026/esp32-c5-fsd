import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;
import java.io.*;
import java.util.*;

public class DecompileMissingRoutes extends GhidraScript {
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
        addXrefsTo(funcs, 0x4822c250L, "/auth/logout");
        addXrefsTo(funcs, 0x4822c208L, "/device/identity");
        addXrefsTo(funcs, 0x4822e11cL, "/api/can/country7ff");
        addXrefsTo(funcs, 0x4822c250L, "logout");

        try (var out = new PrintWriter(new File(getScriptArgs()[0]), "UTF-8")) {
            out.printf("Total funcs: %d%n", funcs.size());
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
