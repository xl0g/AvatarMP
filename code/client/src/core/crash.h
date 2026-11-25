#pragma once

#include <cstdint>

// Crash reports (docs/design/crash_diagnostics.md). The game dies far from where we broke it: a
// guarded call that faults half way leaves the game's heap half changed, and the crash comes later
// in the game's own code. Three things to find the real place:
//  - a minidump, AvatarMP/crashes/<yyyymmdd-hhmmss>.dmp, and a .txt beside it (the exception, the
//    faulting thread's stack, the breadcrumbs), written once, on the first fatal exception;
//  - breadcrumbs: the last 256 things the client did to the game (spawns, looks, mounts...);
//  - strict mode (`strict 1` in AvatarMP/switches.txt): a guarded call that faults writes the report
//    at the fault and lets the exception go on, instead of swallowing it.
namespace AvatarMP::Core {
    // A breadcrumb: the tag (copied, up to 39 characters: a game module reload may unmap a static
    // string) and two values. Lock-free, any thread, a few nanoseconds; never fails.
    void Crumb(const char *tag, uintptr_t a = 0, uintptr_t b = 0);

    // The __except filter of a guarded call into the game: use AVATARMP_EXCEPT. Drops a breadcrumb
    // with the exception code and address. In strict mode the crash report is written here, at the
    // fault (the stack is still whole in a filter), and the exception goes on searching
    // (EXCEPTION_CONTINUE_SEARCH); else it is handled (EXCEPTION_EXECUTE_HANDLER), as before.
    // exceptionPointers: GetExceptionInformation().
    int ExceptFilter(void *exceptionPointers, const char *file, int line);

    // Strict mode, from the test switch `strict` (core/test_switches.h). Off by default.
    void SetStrictMode(bool on);

    namespace Crash {
        // The core only (AvatarMPClient.dll), from InitClient: the unhandled exception filter, the
        // vectored handler for fatal codes, dbghelp.dll and the thread that writes the minidump.
        void Install();
        // The core only, main thread, every frame: puts our unhandled exception filter back in front
        // when something (the game, its crash reporter) set its own after us; theirs runs after ours.
        void Poll();
    } // namespace Crash
} // namespace AvatarMP::Core

// `__except (AVATARMP_EXCEPT)` in place of `__except (EXCEPTION_EXECUTE_HANDLER)` around a call into
// the game or a write into its memory. Plain guarded reads (ReadPointer, ReadInt, ReadGuid...) keep
// EXCEPTION_EXECUTE_HANDLER: they are expected to fault on a stale pointer and change nothing when
// they do, so strict mode must not stop the game for them.
#define AVATARMP_EXCEPT ::AvatarMP::Core::ExceptFilter(GetExceptionInformation(), __FILE__, __LINE__)
