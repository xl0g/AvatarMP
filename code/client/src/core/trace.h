#pragma once

#include <cstddef>
#include <cstdint>

namespace AvatarMP::Core {
    // A line in AvatarMP/trace.log, written and flushed at once: what the client got through when
    // the game crashes before the logger flushes.
    void Trace(const char *format, ...);

    // Exceptions raised in the process since the client loaded (all, not only the traced ones).
    uint64_t ExceptionsRaised();

    // The return addresses from a thread context (a CONTEXT), unwound; up to max.
    int WalkStackFrom(const void *context, uintptr_t *frames, int max);

    // "module+offset" for a code address.
    void DescribeAddress(const void *address, char *out, size_t size);

    // Traces the first exceptions raised in the process, with the module they come from.
    void InstallExceptionTrace();
} // namespace AvatarMP::Core
