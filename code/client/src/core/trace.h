#pragma once

#include <cstddef>

namespace AvatarMP::Core {
    // A line in AvatarMP/trace.log, written and flushed at once: what the client got through when
    // the game crashes before the logger flushes.
    void Trace(const char *format, ...);

    // "module+offset" for a code address.
    void DescribeAddress(const void *address, char *out, size_t size);

    // Traces the first exceptions raised in the process, with the module they come from.
    void InstallExceptionTrace();
} // namespace AvatarMP::Core
