// Decompiles the functions at the given addresses (script arguments) and prints their C.
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;

public class Decompile extends GhidraScript {
    @Override
    public void run() throws Exception {
        DecompInterface decomp = new DecompInterface();
        decomp.openProgram(currentProgram);
        for (String arg : getScriptArgs()) {
            Address addr = toAddr(arg);
            Function fn = getFunctionContaining(addr);
            if (fn == null) {
                fn = createFunction(addr, null);
            }
            if (fn == null) {
                println("=== " + arg + ": no function");
                continue;
            }
            DecompileResults res = decomp.decompileFunction(fn, 120, monitor);
            println("=== " + arg + " " + fn.getName() + " @ " + fn.getEntryPoint());
            println(res.decompileCompleted() ? res.getDecompiledFunction().getC() : "decompile failed: " + res.getErrorMessage());
        }
    }
}
