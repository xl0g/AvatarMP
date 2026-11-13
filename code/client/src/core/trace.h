#pragma once

namespace AvatarMP::Core {
    // A line in AvatarMP/trace.log, written and flushed at once: what the client got through when
    // the game crashes before the logger flushes.
    void Trace(const char *format, ...);

    // Traces the first exceptions raised in the process, with the module they come from.
    void InstallExceptionTrace();
} // namespace AvatarMP::Core
