// Post-script for analyzeHeadless (decompile.sh): writes the decompiled C of the functions holding
// the given addresses to a file. An address prefixed "x:" also lists the references to it.
// Arguments: <out file> <address>...
//@category AvatarMP

import java.io.FileWriter;
import java.io.PrintWriter;

import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;

public class Decompile extends GhidraScript {
    @Override
    protected void run() throws Exception {
        String[] args = getScriptArgs();
        DecompInterface decompiler = new DecompInterface();
        decompiler.openProgram(currentProgram);
        try (PrintWriter out = new PrintWriter(new FileWriter(args[0]))) {
            for (int i = 1; i < args.length; i++) {
                boolean refs = args[i].startsWith("x:");
                String text = refs ? args[i].substring(2) : args[i];
                Address address = toAddr(Long.parseUnsignedLong(text.replaceFirst("^0[xX]", ""), 16));
                Function function = getFunctionContaining(address);
                out.println("===== " + text + " in " + describe(function));
                if (refs) {
                    for (Reference ref : getReferencesTo(address)) {
                        out.println("  ref from " + ref.getFromAddress() + " " + ref.getReferenceType() + " in "
                            + describe(getFunctionContaining(ref.getFromAddress())));
                    }
                }
                if (function != null) {
                    DecompileResults result = decompiler.decompileFunction(function, 120, monitor);
                    out.println(result.decompileCompleted() ? result.getDecompiledFunction().getC()
                        : "decompile failed: " + result.getErrorMessage());
                }
            }
        }
    }

    private static String describe(Function function) {
        return function == null ? "no function" : function.getName() + " @" + function.getEntryPoint();
    }
}
