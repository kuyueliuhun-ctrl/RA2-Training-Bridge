import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.program.model.lang.OperandType;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.InstructionIterator;
import ghidra.program.model.scalar.Scalar;
import java.io.BufferedWriter;
import java.io.FileWriter;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

public class FindDisp extends GhidraScript {
    public void run() throws Exception {
        String out = System.getenv("DUMP_OUT");
        if (out == null) { out = "finddisp.txt"; }
        String spec = System.getenv("DISP_LIST");
        if (spec == null) { spec = "0x1e3"; }
        Set<Long> targets = new HashSet<Long>();
        for (String s : spec.split(",")) { targets.add(Long.parseLong(s.trim().replace("0x", ""), 16)); }
        PrintWriter w = new PrintWriter(new BufferedWriter(new FileWriter(out)));
        Map<Function, List<String>> hits = new HashMap<Function, List<String>>();
        InstructionIterator ii = currentProgram.getListing().getInstructions(true);
        int total = 0;
        while (ii.hasNext()) {
            Instruction ins = ii.next();
            for (int op = 0; op < ins.getNumOperands(); op++) {
                Object[] objs = ins.getOpObjects(op);
                for (Object o : objs) {
                    if (!(o instanceof Scalar)) { continue; }
                    long v = ((Scalar) o).getUnsignedValue();
                    if (!targets.contains(v)) { continue; }
                    Function f = getFunctionContaining(ins.getAddress());
                    List<String> l = hits.get(f);
                    if (l == null) { l = new ArrayList<String>(); hits.put(f, l); }
                    if (l.size() < 8) { l.add(ins.getAddress() + "  " + ins.toString()); }
                    total++;
                }
            }
        }
        w.println("# displacement hits: " + total + "  functions: " + hits.size());
        for (Map.Entry<Function, List<String>> e : hits.entrySet()) {
            Function f = e.getKey();
            w.println("\n## " + (f == null ? "(no function)" : f.getName() + " @" + f.getEntryPoint() + " size=" + f.getBody().getNumAddresses()));
            for (String s : e.getValue()) { w.println("   " + s); }
        }
        DecompInterface di = new DecompInterface();
        di.openProgram(currentProgram);
        int n = 0;
        for (Map.Entry<Function, List<String>> e : hits.entrySet()) {
            n++;
            if (n > 4 || e.getKey() == null) { continue; }
            Function f = e.getKey();
            w.println("\n##### DECOMP " + f.getName() + " @" + f.getEntryPoint());
            DecompileResults res = di.decompileFunction(f, 120, monitor);
            if (res != null && res.decompileCompleted()) { w.println(res.getDecompiledFunction().getC()); }
            else { w.println("(decompile failed)"); }
        }
        w.close();
        println("FindDisp done -> " + out + " hits=" + total + " fns=" + hits.size());
    }
}
