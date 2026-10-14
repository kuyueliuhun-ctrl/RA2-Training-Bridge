import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Data;
import ghidra.program.model.listing.DataIterator;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.symbol.ReferenceManager;
import java.io.BufferedWriter;
import java.io.FileWriter;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

public class StrXref extends GhidraScript {
    public void run() throws Exception {
        String out = System.getenv("DUMP_OUT");
        if (out == null) { out = "strxref.txt"; }
        String find = System.getenv("STR_FIND");
        if (find == null) { find = "SW.FireIntoShroud"; }
        String[] needles = find.split(",");
        PrintWriter w = new PrintWriter(new BufferedWriter(new FileWriter(out)));
        ReferenceManager rm = currentProgram.getReferenceManager();
        DecompInterface di = new DecompInterface();
        di.openProgram(currentProgram);
        Set<Function> fns = new LinkedHashSet<Function>();
        DataIterator it = currentProgram.getListing().getDefinedData(true);
        while (it.hasNext()) {
            Data d = it.next();
            Object v = null;
            try { v = d.getValue(); } catch (Exception e) { continue; }
            if (!(v instanceof String)) { continue; }
            String s = (String) v;
            for (String n : needles) {
                if (s.indexOf(n) < 0) { continue; }
                w.println("STRING \"" + s + "\" @" + d.getAddress());
                Iterator<Reference> ri = rm.getReferencesTo(d.getAddress());
                while (ri.hasNext()) {
                    Reference r = ri.next();
                    Function f = getFunctionContaining(r.getFromAddress());
                    w.println("   ref " + r.getFromAddress() + " " + r.getReferenceType() + "  in " + (f == null ? "(none)" : f.getName() + " @" + f.getEntryPoint()));
                    if (f != null) { fns.add(f); }
                }
            }
        }
        w.println("\n=== functions: " + fns.size() + " ===");
        int n = 0;
        for (Function f : fns) {
            n++;
            if (n > 6) { break; }
            w.println("\n##### " + f.getName() + " @" + f.getEntryPoint() + " size=" + f.getBody().getNumAddresses());
            DecompileResults res = di.decompileFunction(f, 120, monitor);
            if (res != null && res.decompileCompleted()) { w.println(res.getDecompiledFunction().getC()); }
            else { w.println("(decompile failed)"); }
        }
        w.close();
        println("StrXref done -> " + out + " functions=" + fns.size());
    }
}
