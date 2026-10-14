import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Data;
import ghidra.program.model.listing.DataIterator;
import ghidra.program.model.listing.Function;
import ghidra.program.model.mem.Memory;
import ghidra.program.model.mem.MemoryBlock;
import java.io.BufferedWriter;
import java.io.FileWriter;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

public class DumpRtti extends GhidraScript {
    private Memory mem;

    private long i32(Address a) {
        try { return mem.getInt(a) & 0xffffffffL; } catch (Exception e) { return -1L; }
    }

    private boolean exec(Address a) {
        try { return mem.getBlock(a).isExecute(); } catch (Exception e) { return false; }
    }

    private String fname(Address a) {
        Function f = currentProgram.getFunctionManager().getFunctionAt(a);
        return f == null ? "" : f.getName();
    }

    private Map<Long, List<Long>> scanRefs(Set<Long> interest) throws Exception {
        Map<Long, List<Long>> out = new HashMap<Long, List<Long>>();
        byte[] buf = new byte[1 << 20];
        for (MemoryBlock b : mem.getBlocks()) {
            if (!b.isInitialized()) { continue; }
            Address start = b.getStart();
            long size = b.getSize();
            long off = 0;
            while (off + 4 <= size) {
                int chunk = (int) Math.min((long) buf.length, size - off);
                chunk = chunk & ~3;
                if (chunk <= 0) { break; }
                int n = mem.getBytes(start.add(off), buf, 0, chunk);
                for (int i = 0; i + 4 <= n; i += 4) {
                    long v = (buf[i] & 0xffL) | ((buf[i + 1] & 0xffL) << 8) | ((buf[i + 2] & 0xffL) << 16) | ((buf[i + 3] & 0xffL) << 24);
                    if (interest.contains(v)) {
                        List<Long> l = out.get(v);
                        if (l == null) { l = new ArrayList<Long>(); out.put(v, l); }
                        l.add(start.getOffset() + off + i);
                    }
                }
                off += chunk;
            }
        }
        return out;
    }

    public void run() throws Exception {
        String outPath = System.getenv("RTTI_OUT");
        if (outPath == null) { outPath = "rtti_dump.txt"; }
        String filter = System.getenv("RTTI_FILTER");
        mem = currentProgram.getMemory();
        PrintWriter w = new PrintWriter(new BufferedWriter(new FileWriter(outPath)));

        Map<Long, String> desc = new HashMap<Long, String>();
        DataIterator it = currentProgram.getListing().getDefinedData(true);
        while (it.hasNext()) {
            Data d = it.next();
            Object v = null;
            try { v = d.getValue(); } catch (Exception e) { continue; }
            if (!(v instanceof String)) { continue; }
            String s = (String) v;
            if (s.startsWith(".?AV") && s.endsWith("@@") && !s.contains("_7type_info") && !s.contains("@6B@")) {
                desc.put(d.getAddress().getOffset(), s);
            }
        }
        w.println("# type descriptors parsed: " + desc.size());

        // pass A: find type_info objects (name pointer at +8)
        Set<Long> want = new HashSet<Long>();
        for (Long k : desc.keySet()) { want.add(k); }
        Map<Long, List<Long>> refsA = scanRefs(want);
        Map<Long, Long> strToTi = new HashMap<Long, Long>();
        for (Map.Entry<Long, List<Long>> e : refsA.entrySet()) {
            for (Long c : e.getValue()) {
                if (i32(toAddr(c + 8)) == e.getKey()) { strToTi.put(e.getKey(), c); break; }
            }
        }
        w.println("# type_info objects: " + strToTi.size());

        // pass B: find COL (pTypeDescriptor at +12)
        Set<Long> wantB = new HashSet<Long>(strToTi.values());
        Map<Long, List<Long>> refsB = scanRefs(wantB);
        Map<Long, List<Long>> tiToCols = new HashMap<Long, List<Long>>();
        for (Map.Entry<Long, List<Long>> e : refsB.entrySet()) {
            List<Long> cols = new ArrayList<Long>();
            for (Long c : e.getValue()) {
                if (i32(toAddr(c + 12)) == e.getKey()) { cols.add(c - 12); }
            }
            if (!cols.isEmpty()) { tiToCols.put(e.getKey(), cols); }
        }

        // pass C: find vtables (COL pointer at vtable-4)
        Set<Long> wantC = new HashSet<Long>();
        for (List<Long> cols : tiToCols.values()) { for (Long c : cols) { wantC.add(c); } }
        Map<Long, List<Long>> refsC = scanRefs(wantC);

        int nVt = 0;
        for (Map.Entry<Long, String> e : desc.entrySet()) {
            String name = e.getValue().substring(4, e.getValue().length() - 2);
            if (filter != null && name.indexOf(filter) < 0) { continue; }
            Long ti = strToTi.get(e.getKey());
            w.println("CLASS " + name + " desc=" + toAddr(e.getKey()) + " ti=" + (ti == null ? "-" : toAddr(ti)));
            if (ti == null) { continue; }
            List<Long> cols = tiToCols.get(ti);
            if (cols == null) { continue; }
            for (Long col : cols) {
                List<Long> vts = refsC.get(col);
                if (vts == null) { continue; }
                for (Long y : vts) {
                    long vstart = y - 4;
                    nVt++;
                    w.println("  VT " + toAddr(vstart) + " col=" + toAddr(col));
                    for (int i = 0; i < 120; i++) {
                        long fp = i32(toAddr(vstart + 4 * i));
                        if (fp < 0x400000L || fp > 0xa00000L) { break; }
                        Address fa = toAddr(fp);
                        if (!exec(fa)) { break; }
                        w.println("    [" + i + "] " + fa + " " + fname(fa));
                    }
                }
            }
        }
        w.println("# vtables=" + nVt);
        w.close();
        println("DumpRtti v2 done -> " + outPath + " desc=" + desc.size() + " ti=" + strToTi.size() + " vtables=" + nVt);
    }
}
