// Post-script for analyzeHeadless (find_operands.sh): lists the functions whose instructions contain
// every given text (e.g. "+ 0xcc]" "+ 0xd4]"), with the matching instructions.
// Arguments: <out file> <text>...
//@category AvatarMP

import java.io.FileWriter;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.List;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.Instruction;

public class FindOperands extends GhidraScript {
    @Override
    protected void run() throws Exception {
        String[] args = getScriptArgs();
        try (PrintWriter out = new PrintWriter(new FileWriter(args[0]))) {
            for (Function function : currentProgram.getFunctionManager().getFunctions(true)) {
                monitor.checkCancelled();
                boolean[] seen = new boolean[args.length];
                List<String> lines = new ArrayList<>();
                for (Instruction insn : currentProgram.getListing().getInstructions(function.getBody(), true)) {
                    String text = insn.toString().toLowerCase();
                    for (int i = 1; i < args.length; i++) {
                        if (text.contains(args[i])) {
                            seen[i] = true;
                            if (i == 1) {
                                lines.add("    " + insn.getAddress() + "  " + text);
                            }
                        }
                    }
                }
                boolean all = true;
                for (int i = 1; i < args.length; i++) {
                    all &= seen[i];
                }
                if (all) {
                    out.println(function.getName() + " @" + function.getEntryPoint());
                    lines.forEach(out::println);
                }
            }
        }
    }
}
