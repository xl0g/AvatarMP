#pragma once

#include "shared/features/player/player_data.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

// The pure checks of PlayerModule on what a client sends: its animation variables and its look.
// Tested in AvatarMPTests (code/tests/player_ut.h).
namespace AvatarMP::Features::Player::Policy {
    // The layouts of code/client (player_clone.cpp, mounts.cpp, guest_movement.cpp), checked
    // before anyone else's game reads them (security audit H3, H6).
    constexpr size_t kMaxAnimationRecords = 1024;   // player_clone.cpp kMaxRecords
    constexpr size_t kMaxAnimationValue   = 0x4950; // kPlayerVarsSize, the larger variable set
    constexpr size_t kMaxMovementBytes    = 6 + 512; // header + the largest packed block
    constexpr size_t kMaxExtraBlockBytes  = 0x400;  // guest_movement.cpp kMaxExtraBytes
    constexpr size_t kMaxExtraBlocks      = 8;

    template <typename T>
    inline T ReadAt(const std::string &data, size_t at) {
        T value;
        std::memcpy(&value, data.data() + at, sizeof(T));
        return value;
    }

    inline bool ValidAnimation(uint8_t part, const std::string &data) {
        const size_t size = data.size();
        if (part <= 1) {
            // int32 stance, uint16 count, then {uint16 index, uint16 size, bytes} each.
            if (size < 6) {
                return false;
            }
            const uint16_t count = ReadAt<uint16_t>(data, 4);
            if (count > kMaxAnimationRecords) {
                return false;
            }
            size_t at = 6;
            for (uint16_t i = 0; i < count; ++i) {
                if (at + 4 > size) {
                    return false;
                }
                const uint16_t index  = ReadAt<uint16_t>(data, at);
                const uint16_t length = ReadAt<uint16_t>(data, at + 2);
                if (index >= kMaxAnimationRecords || length > kMaxAnimationValue || at + 4 + length > size) {
                    return false;
                }
                at += 4 + length;
            }
            return at == size;
        }
        if (part == 2) {
            // u8 version, u8 kind (2 on foot, 7 flying, 8 riding), [u32 time], packed block.
            const uint8_t kind = size >= 2 ? static_cast<uint8_t>(data[1]) : 0;
            return size > 2 && size <= kMaxMovementBytes && (kind == 2 || kind == 7 || kind == 8);
        }
        // u8 version 1, then {u8 tag, u16 length, bytes} per block.
        if (data[0] != 1) {
            return false;
        }
        size_t at = 1, blocks = 0;
        while (at < size) {
            if (at + 3 > size || ++blocks > kMaxExtraBlocks) {
                return false;
            }
            const uint16_t length = ReadAt<uint16_t>(data, at + 1);
            if (length > kMaxExtraBlockBytes || at + 3 + length > size) {
                return false;
            }
            at += 3 + length;
        }
        return true;
    }

    // Face sliders as the appearance editor has them (0..1), finite (security audit M5).
    inline Shared::Entities::PlayerLook SanitizedLook(const Shared::Entities::PlayerLook &in) {
        Shared::Entities::PlayerLook look = in;
        look.known                        = 1;
        look.isMale                       = look.isMale ? 1 : 0;
        look.reserved                     = 0;
        look.itemCount                    = static_cast<uint8_t>(std::min<size_t>(look.itemCount, Shared::Entities::PlayerLook::kMaxItems));
        for (float &value : look.facial) {
            value = std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : 0.5f;
        }
        return look;
    }
} // namespace AvatarMP::Features::Player::Policy
