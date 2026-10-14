import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;
import java.nio.file.*;

public class DumpFuncs extends GhidraScript {
    public void run() throws Exception {
        String out = System.getenv("DUMP_OUT");
        if (out == null) out = "E:\\RA_r\\.local\\ghidra_funcs.txt";
        DecompInterface di = new DecompInterface();
        di.openProgram(currentProgram);
        StringBuilder sb = new StringBuilder();
        for (String a : getScriptArgs()) {
            long v = Long.parseLong(a.replace("0x", ""), 16);
            Address ad = currentProgram.getAddressFactory().getDefaultAddressSpace().getAddress(v);
            Function f = getFunctionAt(ad);
            if (f == null) f = getFunctionContaining(ad);
            sb.append("===== ").append(a).append(" =====\n");
            if (f == null) { sb.append("(未定义函数)\n\n"); continue; }
            sb.append("name: ").append(f.getName()).append("   entry: ").append(f.getEntryPoint())
              .append("   size: ").append(f.getBody().getNumAddresses()).append("\n");
            sb.append("[调用者 callers]\n");
            int n = 0;
            for (Reference r : getReferencesTo(f.getEntryPoint())) {
                if (!r.getReferenceType().isCall() && !r.getReferenceType().isJump()) continue;
                Function cf = getFunctionContaining(r.getFromAddress());
                sb.append("   <- ").append(r.getFromAddress()).append("  ")
                  .append(cf == null ? "(?) " : cf.getName() + " @" + cf.getEntryPoint()).append("\n");
                if (++n > 12) { sb.append("   ...\n"); break; }
            }
            sb.append("[被调用 callees]\n");
            n = 0;
            for (Function c : f.getCalledFunctions(monitor)) {
                sb.append("   -> ").append(c.getName()).append(" @").append(c.getEntryPoint()).append("\n");
                if (++n > 14) { sb.append("   ...\n"); break; }
            }
            DecompileResults res = di.decompileFunction(f, 90, monitor);
            sb.append("[反编译]\n");
            if (res != null && res.decompileCompleted()) sb.append(res.getDecompiledFunction().getC());
            else sb.append("(反编译失败)");
            sb.append("\n\n");
        }
        Files.write(Paths.get(out), sb.toString().getBytes("UTF-8"));
        println("DumpFuncs: wrote " + out + " chars=" + sb.length());
    }
}