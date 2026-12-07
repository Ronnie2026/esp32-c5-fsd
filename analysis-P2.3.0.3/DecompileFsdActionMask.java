// Decompile 0x480f1dfa (action_mask evaluator) and 0x48137dd6 (fsdAutoStart/DND config applier).
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import java.io.*;
import java.util.*;

public class DecompileFsdActionMask extends GhidraScript {
    @Override
    public void run() throws Exception {
        long[] addrs = new long[] {
            0x480f1dfaL, 0x48137dd6L, 0x48106d20L, 0x48078804L, 0x480c7544L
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
