import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;
import java.io.*;
import java.util.*;

public class DecompileRemainingVehicleModules extends GhidraScript {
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
        addXrefsTo(funcs, 0x48235c8cL, "ambient679");
        addXrefsTo(funcs, 0x48226414L, "ambient_tx_fault");
        addXrefsTo(funcs, 0x48235c74L, "autoPark293");
        addXrefsTo(funcs, 0x48235c98L, "doorRequest1F9");
        addXrefsTo(funcs, 0x48235cb8L, "benchDoor102");
        addXrefsTo(funcs, 0x48235c08L, "driverSeat30A");
        addXrefsTo(funcs, 0x48225210L, "fog_pilot");
        addXrefsTo(funcs, 0x482294d4L, "autopark_control");
        addXrefsTo(funcs, 0x4822d1f0L, "stalkControlVersion");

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
