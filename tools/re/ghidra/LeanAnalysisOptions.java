// Pre-script for analyzeHeadless: switches off the analyzers that take hours on afop_dump.exe and
// add little for our work (Decompiler Parameter ID, Aggressive Instruction Finder, Create Address
// Tables: the last one is where a JDK 27 run crashed, 2026-11-26). Functions decompile on demand.
//@category AvatarMP

import java.util.Map;

import ghidra.app.script.GhidraScript;

public class LeanAnalysisOptions extends GhidraScript {
    private static final String[] OFF = {
        "Decompiler Parameter ID",
        "Aggressive Instruction Finder",
        "Create Address Tables",
        // Runs the decompiler on every function with an indirect jump, in parallel: the memory.
        "Decompiler Switch Analysis",
    };

    @Override
    protected void run() throws Exception {
        Map<String, String> options = getCurrentAnalysisOptionsAndValues(currentProgram);
        for (String name : OFF) {
            if (options.containsKey(name)) {
                setAnalysisOption(currentProgram, name, "false");
                println("analysis option off: " + name);
            }
            else {
                println("analysis option not found (left as it is): " + name);
            }
        }
    }
}
