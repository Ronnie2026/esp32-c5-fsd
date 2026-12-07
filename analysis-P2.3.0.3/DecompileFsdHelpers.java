// Decompile 0x480f19d2 and 0x48137cd4 and 0x48167ba6 (POST /api/assist-mode/config) and 0x48044124 (v14 json builder).
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import java.io.*;

public class DecompileFsdHelpers extends GhidraScript {
    @Override
    public void run() throws Exception {
        long[] addrs = new long[] {
            0x480f19d2L, 0x48137cd4L, 0x48167ba6L, 0x48044124L, 0x48044be2L, 0x4803e6b6L
        };
        try (var out = new PrintWriter(new File(getScriptArgs()[0]), "UTF-8")) {
            var decompiler = new DecompInterface();
            try {
                decompiler.openProgram(currentProgram);
                for (long a : addrs) {
                    Address addr = toAddr(a);
                    Function f = getFunctionContaining(addr);
                    if (f == null) { disassemble(addr); f = createFunction(addr, null); }
                    if (f == null) continue;
                    out.printf("%n===== FUNC %s @ %s =====%n", f.getName(), f.getEntryPoint());
                    var res = decompiler.decompileFunction(f, 90, monitor);
                    out.println(res.decompileCompleted() ? res.getDecompiledFunction().getC() : res.getErrorMessage());
                }
            } finally {
                decompiler.dispose();
            }
        }
    }
}
