import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import java.io.*;
import java.util.*;

public class DecompileDndCoreAndMask extends GhidraScript {
    @Override
    public void run() throws Exception {
        var targets = new LinkedHashMap<String, Long>();
        targets.put("dnd_torque_calc_4805a48c", 0x4805a48cL);
        targets.put("sync_cfg_gate_480c7544", 0x480c7544L);
        targets.put("sync_cfg_step_480f19d2", 0x480f19d2L);
        targets.put("apply_cfg_store_48137a96", 0x48137a96L);

        try (var out = new PrintWriter(new File(getScriptArgs()[0]), "UTF-8")) {
            var decompiler = new DecompInterface();
            try {
                decompiler.openProgram(currentProgram);
                for (var entry : targets.entrySet()) {
                    Address addr = toAddr(entry.getValue());
                    Function f = getFunctionContaining(addr);
                    if (f == null) { disassemble(addr); f = createFunction(addr, null); }
                    if (f == null) { out.printf("MISSING %s%n", entry.getKey()); continue; }
                    out.printf("%n============================================================%n");
                    out.printf("FUNC [%s] %s @ %s%n", entry.getKey(), f.getName(), f.getEntryPoint());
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
