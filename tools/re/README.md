# Reverse-engineering tools

`afop.exe` ships packed (VMProtect, Denuvo): work from a dump of the running game.

1. Create an empty `dump.flag` in the client folder (`AvatarMP/` beside `afop.exe`) and start the game.
   On its first frame the client writes `AvatarMP/afop_dump.exe` and deletes the flag. The dump is
   laid out like memory and based where the game was loaded.
2. `tools/re/ghidra_import.sh <path>/afop_dump.exe` imports and analyses it into `_external/ghidra`
   (hours; run it in the background).
3. `tools/re/decompile.sh <addr>...` prints the C of functions from that project.

Python helpers, run on the dump (`python3 tools/re/<tool>.py <dump> ...`):

- `pefind.py <string>` – a string, the data pointing to it and the code referencing it
- `petable.py <va> [n]` – qwords around a VA (vtables), with the strings they point to
- `funcstart.py <va>...` – the function holding each VA, from `.pdata`
- `prevfunc.py <va>` – a function start guessed from padding, where `.pdata` has nothing
- `callers.py <va>` – `call` sites of a function
- `xref.py <va>` – RIP-relative references to a VA
- `sigmaker.py <va>...` – the shortest unique byte pattern at a function

Without a dump, `python3 -I tools/re/symbolize.py <trace.log | crash .txt | address...>` names the
`afop.exe+...` addresses of a trace or crash report from the names already in the repository
(trace sets, code constants, docs/re): docs/design/crash_diagnostics.md.

`python3 -I tools/re/mmb.py <file.mmb> [--check <file.cast>]` reads LOD0 positions, UV0, triangles and
skinning (bone indices, weights, skeleton) of a mesh file (docs/re/mmb_format.md).

Redo the dump after every game update: addresses change, patterns should not.
