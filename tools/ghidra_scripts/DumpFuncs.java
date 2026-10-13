import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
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
            sb.append("name: ").append(f.getName()).append("   entry: ").append(f.getEntryPoint()).append("   size: ").append(f.getBody().getNumAddresses()).append("\n");
            DecompileResults r = di.decompileFunction(f, 90, monitor);
            if (r != null && r.decompileCompleted()) sb.append(r.getDecompiledFunction().getC());
            else sb.append("(反编译失败)");
            sb.append("\n\n");
        }
        Files.write(Paths.get(out), sb.toString().getBytes("UTF-8"));
        println("DumpFuncs: wrote " + out + " chars=" + sb.length());
    }
}