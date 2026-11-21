#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// Animation variable records (player and mount variable sets) hold, beside plain values, some that
// point into the owning game's heap (2026-11-21: record 128, 28 bytes, a pointer at value +12, on both
// sets). Copied to another game, such a pointer is freed or written through there and corrupts its
// heap (afop.exe+3311228, the allocator's free list, seconds later). Only plain values cross.
namespace AvatarMP::Game::AnimRecords {
    // An address in a process's heap or stacks: above 4 GB (a value's high half is then a small
    // integer, which floats and float pairs never are), user space, 8-aligned.
    inline bool LooksLikePointer(uint64_t qword) {
        return (qword >> 32) != 0 && qword <= 0x7FFFFFFFFFFFull && (qword & 7) == 0;
    }

    // Whether the value span [value, value + size) of the set at `vars` holds a pointer now.
    inline bool SpanHoldsPointer(const uint8_t *vars, uint32_t value, uint32_t size) {
        for (uint32_t at = (value + 7) & ~7u; at + 8 <= value + size; at += 8) {
            uint64_t qword = 0;
            std::memcpy(&qword, vars + at, 8);
            if (LooksLikePointer(qword)) {
                return true;
            }
        }
        return false;
    }

    // Copies a record's value into the set at `vars`, keeping every aligned qword where either side
    // holds a pointer (one null when the records were found).
    inline void WriteValue(uint8_t *vars, const uint8_t *block, uint32_t value, uint32_t size) {
        uint32_t at        = value;
        const uint32_t end = value + size;
        while (at < end) {
            const uint32_t aligned = (at + 7) & ~7u;
            if (at < aligned) {
                const uint32_t n = (aligned < end ? aligned : end) - at;
                std::memcpy(vars + at, block + at, n);
                at += n;
                continue;
            }
            if (at + 8 > end) {
                std::memcpy(vars + at, block + at, end - at);
                break;
            }
            uint64_t mine = 0, theirs = 0;
            std::memcpy(&mine, vars + at, 8);
            std::memcpy(&theirs, block + at, 8);
            if (!LooksLikePointer(mine) && !LooksLikePointer(theirs)) {
                std::memcpy(vars + at, &theirs, 8);
            }
            at += 8;
        }
    }
} // namespace AvatarMP::Game::AnimRecords
