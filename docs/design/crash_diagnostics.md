# Crash diagnostics

Status: written 2026-11-25, not yet built nor run in the game.

A crash rarely happens where we broke the game. A guarded call into the game (`__try`/`__except`) that faults half way is swallowed, the game's heap or one of its objects is left half changed, and the game dies later in its own code. Three things find the real place: a minidump, breadcrumbs, and strict mode. Code: `code/client/src/core/crash.{h,cpp}`.

## What is written

On a fatal exception (one final report per process, the unhandled one; up to three provisional ones before it, see below):

| File | What |
|---|---|
| `AvatarMP/crashes/<yyyymmdd-hhmmss>-<pid>[-p<n>].dmp` | the minidump: every thread's stack and registers, the memory they point to, the module lists (`MiniDumpWithIndirectlyReferencedMemory \| MiniDumpWithThreadInfo \| MiniDumpWithUnloadedModules`; no full memory) |
| `AvatarMP/crashes/<yyyymmdd-hhmmss>-<pid>[-p<n>].txt` | the exception, the registers, the faulting thread's stack (`afop.exe+offset`), where afop.exe was loaded, and the breadcrumbs, oldest first |
| `AvatarMP/trace.log` | the same, as `crash:` lines |

Fatal means: unhandled (our `SetUnhandledExceptionFilter`; a filter set after ours, by the game or its crash reporter, is put behind ours within a second and still runs), or seen by the vectored handler as a heap corruption, a stack overflow, a fail fast (`/GS`, invalid CRT parameter) or a non-continuable error; or a guarded call's fault in strict mode. The vectored handler and strict mode see an exception before any handler has had its say, so their reports are provisional (`-p<n>`, at most three): one a handler takes does not use up the final report of the real crash. On Windows 8 and later a fail fast (`__fastfail`: `/GS` 0xC0000409, the CRT's invalid parameter 0xC0000417) ends the process without user-mode exception dispatch: no report for those there (Wine may still dispatch them).

The minidump comes from the game's own `dbghelp.dll` (beside `afop.exe`, loaded by name at start; under Wine its builtin otherwise). A thread made at start writes the report, while the faulting thread waits: the faulting thread may hold the loader lock or have no stack left. If the trace says `MiniDumpWriteDump NOT found` at start, there will be a .txt and no .dmp.

## Breadcrumbs

`Core::Crumb("tag", a, b)` (`core/crash.h`): a ring of the last 256, lock-free, from any thread and both DLLs. Each keeps the tick, the thread, the tag (copied: a reloaded game module unmaps its strings) and two values. They mark what we do to the game's characters:

| Tag | a, b |
|---|---|
| `job spawn`, `job spawned` | player, character index / agent |
| `job despawn`, `job despawn close`, `job free`, `park persistence` | player or character index, agent or client |
| `job look`, `look change`, `look apply` | player or index, agent (`look apply` b: 1 remote, 2 clone, 4 items) |
| `job mount-up`, `job dismount`, `mount up`, `mount spawn`, `mount bare link`, `dismount`, `mount release`, `native mount up`, `native dismount` | player or rider, mount |
| `clone build client`, `clone create agent`, `clone add to world`, `clone forget`, `respawn` | character index, client or agent |
| `guest request gear` / `features` / `gender` / `outfit`, `guest clear outfit` | agent |
| `server npc spawn`, `server npc despawn` | server NPC id, record |
| `except <file>:<line>` | exception code, address: a guarded call faulted (swallowed unless strict) |

## Strict mode

In `AvatarMP/switches.txt` (read once a second, `core/test_switches.h`):

```
strict 1
```

Off when absent. Every guarded call into the game or write into its memory ends in `__except (AVATARMP_EXCEPT)`: in strict mode its first fault writes the report right there (the filter runs before the stack unwinds, so the dump shows the faulting call and our caller), and the exception is not handled: it goes on to the game's handlers and, usually, ends the game. Off, it is handled as before, with an `except` breadcrumb. Plain guarded reads (`ReadPointer`, `ReadGuid`, ...) keep `EXCEPTION_EXECUTE_HANDLER`: a stale pointer is expected there and the read changes nothing.

Use strict for a test session that hunts a crash, not for play.

## Opening a dump

Under Proton the game's prefix holds it: `<library>/steamapps/compatdata/<appid>/pfx/drive_c/...`, or beside the game, `AvatarMP/crashes/`.

- WinDbg on a Windows machine is simplest: `windbg -z <file>.dmp`, then `.ecxr` (the faulting context), `k` (its stack), `~*k` (every thread), `lm` (modules). There are no symbols for afop.exe: frames read `afop+0x18cdb90`.
- Under Wine: `wine windbg.exe -z <file>.dmp` (WinDbg from the Windows SDK's Debugging Tools; WinDbg Preview does not run under Wine). `winedbg --minidump` writes dumps but does not read them.
- Without WinDbg the .txt beside the dump has the faulting stack and the breadcrumbs already.

A Debug or RelWithDebInfo build leaves PDBs beside our DLLs (the beta package leaves them out): `.sympath+ <build bin folder>` then names our frames in WinDbg.

## Naming the game's frames

```
python3 -I tools/re/symbolize.py AvatarMP/crashes/20261125-201500.txt
python3 -I tools/re/symbolize.py AvatarMP/trace.log
python3 -I tools/re/symbolize.py afop.exe+18cdb90 0x1418CDB90
```

Each `afop.exe+offset` (or absolute address, against the base the .txt gives) gets the nearest known function at or before it, from `tools/re/trace_sets/*.txt`, the RVA constants and resolved function pointers in `code/`, and the addresses named in `docs/re/`. Names more than 0x2000 away are flagged `far?`: often the notes named a call site, or the function is not in the notes yet; `tools/re/funcstart.py` on a dump gives the real start.
