// Ghidra Java script to decompile remaining CAN subsystems
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.program.model.address.Address;
import ghidra.program.model.address.AddressSpace;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionManager;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.symbol.ReferenceManager;

import java.io.FileWriter;
import java.io.PrintWriter;
import java.util.*;

public class DecompileRemainingSubsystems extends GhidraScript {
    @Override
    public void run() throws Exception {
        long[] strAddrs = {
            0x48232d4cL, 0x48232dd8L, 0x48232e20L, 0x48232e78L,
            0x482251d4L, 0x48225240L, 0x48225200L, 0x48225208L,
            0x48227e90L, 0x48227da8L, 0x482334bcL
        };
        String[] strLabels = {
            "gear.master", "gear.brake", "gear.obstacle", "gear.park_steering",
            "gUssPreset", "bpre_m", "fog_brk", "fog_rev",
            "seat.scenes", "ap.auto_blinker", "ap.tlssc"
        };
        long[] funcAddrs = {
            0x4811002aL, 0x480ff862L, 0x4811e212L, 0x4811d968L, 0x480c7544L
        };
        String[] funcLabels = {
            "door_1f9_or_proc", "lighting_fog_sub_480ff862",
            "lighting_fog_tx_4811e212", "lighting_fog_fb_4811d968",
            "autopark_cond_480c7544"
        };

        FunctionManager fm = currentProgram.getFunctionManager();
        ReferenceManager refMgr = currentProgram.getReferenceManager();
        AddressSpace space = currentProgram.getAddressFactory().getDefaultAddressSpace();

        TreeMap<Long, Function> funcs = new TreeMap<>();
        HashMap<Long, List<String>> tags = new HashMap<>();

        for (int i = 0; i < strAddrs.length; i++) {
            Address addr = space.getAddress(strAddrs[i]);
            for (Reference r : refMgr.getReferencesTo(addr)) {
                Function f = fm.getFunctionContaining(r.getFromAddress());
                if (f != null) {
                    long off = f.getEntryPoint().getOffset();
                    funcs.put(off, f);
                    tags.computeIfAbsent(off, k -> new ArrayList<>())
                        .add(String.format("xref:%s@0x%08x", strLabels[i], r.getFromAddress().getOffset()));
                }
            }
        }

        for (int i = 0; i < funcAddrs.length; i++) {
            Address addr = space.getAddress(funcAddrs[i]);
            Function f = fm.getFunctionAt(addr);
            if (f == null) f = fm.getFunctionContaining(addr);
            if (f != null) {
                long off = f.getEntryPoint().getOffset();
                funcs.put(off, f);
                tags.computeIfAbsent(off, k -> new ArrayList<>()).add(funcLabels[i]);
            }
        }

        DecompInterface ifc = new DecompInterface();
        ifc.openProgram(currentProgram);

        String outPath = "/Users/ronnie_mac/Documents/vs code project/esp32-c5-fsd/analysis-P2.3.0.3/remaining-can-subsystems-decompile.txt";
        try (PrintWriter pw = new PrintWriter(new FileWriter(outPath))) {
            pw.println("# Remaining CAN subsystems decompilation (Ghidra 12.2)");
            pw.printf("# Total unique functions: %d%n%n", funcs.size());
            for (Map.Entry<Long, Function> e : funcs.entrySet()) {
                Function f = e.getValue();
                List<String> t = tags.get(e.getKey());
                pw.println("============================================================");
                pw.printf("FUNC %s @ %s [%s]%n", f.getName(), f.getEntryPoint(), String.join(", ", t));
                pw.println("============================================================");
                DecompileResults res = ifc.decompileFunction(f, 60, monitor);
                if (res != null && res.decompileCompleted()) {
                    pw.println(res.getDecompiledFunction().getC());
                } else {
                    pw.println("// DECOMPILE FAILED");
                }
                pw.println();
            }
        }
        println("WROTE " + funcs.size() + " functions to " + outPath);
    }
}
