#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cmath>

// Animation variable records (player and mount variable sets) hold, beside plain values, some that
// point into the owning game's heap (2026-11-21: record 128, 28 bytes, a pointer at value +12, on both
// sets). Copied to another game, such a pointer is freed or written through there and corrupts its
// heap (afop.exe+3311228, the allocator's free list, seconds later). Only plain values cross.
namespace AvatarMP::Game::AnimRecords {
    // An address in a process's heap, stacks or modules (user space, 0x10000..0x7FFF'FFFF'FFFF), whatever
    // its alignment: above 4 GB the value's high half is a small integer, which floats and float pairs
    // never are (their high float would be a denormal); below 4 GB it is one unless its low half reads
    // as a plain value, a small integer or a float of everyday size (security_audit_2026-12-10.md H3:
    // the 8-aligned, above-4-GB test let misaligned and low addresses through). Checked on the three
    // recordings of tests/recordings: no record value of theirs reads as an address.
    inline bool LooksLikePointer(uint64_t qword) {
        if (qword < 0x10000 || qword > 0x7FFFFFFFFFFFull) {
            return false;
        }
        if (qword >> 32) {
            return true;
        }
        const uint32_t low = static_cast<uint32_t>(qword);
        if (static_cast<int32_t>(low) >= -65536 && static_cast<int32_t>(low) <= 65536) {
            return false;
        }
        float value = 0;
        std::memcpy(&value, &low, 4);
        const float magnitude = std::fabs(value);
        return !(std::isfinite(value) && (magnitude == 0.0f || (magnitude >= 1e-20f && magnitude <= 1e20f)));
    }

    // Neither half a NaN or an infinity, unless it is a small integer (-1 and the like).
    inline bool PlainQword(uint64_t qword) {
        for (const uint32_t half : {static_cast<uint32_t>(qword), static_cast<uint32_t>(qword >> 32)}) {
            const int32_t asInt = static_cast<int32_t>(half);
            if (((half >> 23) & 0xFF) == 0xFF && (asInt < -65536 || asInt > 65536)) {
                return false;
            }
        }
        return true;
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
    // holds a pointer or theirs is not a plain value. A span null when the records were found (so its
    // type was not left out) is covered by the same test on every write: ours now, theirs as sent.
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
            if (!LooksLikePointer(mine) && !LooksLikePointer(theirs) && PlainQword(theirs)) {
                std::memcpy(vars + at, &theirs, 8);
            }
            at += 8;
        }
    }
} // namespace AvatarMP::Game::AnimRecords
