#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace AvatarMP::Core {
    // A line in AvatarMP/trace.log, written and flushed at once: what the client got through when
    // the game crashes before the logger flushes.
    void Trace(const char *format, ...);

    // True the first time a key (an agent, an instance) is seen in this table: a per-thing trace once, not on
    // every switch between two things (two remote players alternating traced every frame). Lock-free; a full
    // table answers false.
    template <size_t N>
    bool FirstSeen(std::atomic<uintptr_t> (&table)[N], uintptr_t key) {
        for (auto &slot : table) {
            uintptr_t value = slot.load(std::memory_order_relaxed);
            if (value == key) {
                return false;
            }
            if (!value) {
                if (slot.compare_exchange_strong(value, key)) {
                    return true;
                }
                if (value == key) {
                    return false;
                }
            }
        }
        return false;
    }

    // Exceptions raised in the process since the client loaded (all, not only the traced ones).
    uint64_t ExceptionsRaised();

    // The return addresses from a thread context (a CONTEXT), unwound; up to max.
    int WalkStackFrom(const void *context, uintptr_t *frames, int max);

    // "module+offset" for a code address.
    void DescribeAddress(const void *address, char *out, size_t size);

    // Traces the first exceptions raised in the process, with the module they come from.
    void InstallExceptionTrace();
} // namespace AvatarMP::Core
