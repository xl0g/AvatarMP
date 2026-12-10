#pragma once

#include "shared/features/player/player_data.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>

// Values from other players (relayed by the server as they were sent) checked before they reach game
// memory (docs/design/security_audit_2026-12-10.md C2, C3, H3, M5). Header only: used by the core
// and by the game module.
namespace AvatarMP::Game::RemoteChecks {
    // Far beyond any place of the map (a few km across), close enough to refuse 1e38 and the like.
    constexpr float kWorldExtent = 100000.0f;

    inline bool Finite(const float *values, size_t count) {
        for (size_t i = 0; i < count; ++i) {
            if (!std::isfinite(values[i])) {
                return false;
            }
        }
        return true;
    }

    inline bool Within(const float *values, size_t count, float limit) {
        for (size_t i = 0; i < count; ++i) {
            if (!std::isfinite(values[i]) || std::fabs(values[i]) > limit) {
                return false;
            }
        }
        return true;
    }

    inline bool InWorld(const float *position) {
        return Within(position, 3, kWorldExtent);
    }

    // A 4-byte value that is a finite float or a small integer (-1 and the like, whose bits are a NaN).
    inline bool PlainDword(uint32_t bits) {
        const int32_t asInt = static_cast<int32_t>(bits);
        return (asInt >= -65536 && asInt <= 65536) || ((bits >> 23) & 0xFF) != 0xFF;
    }

    inline bool PlainBytes(const uint8_t *bytes, size_t size) {
        for (size_t at = 0; at + 4 <= size; at += 4) {
            uint32_t bits = 0;
            std::memcpy(&bits, bytes + at, 4);
            if (!PlainDword(bits)) {
                return false;
            }
        }
        return true;
    }

    // The look's face sliders (the editor's range, 0..1); a non-finite one at the middle.
    inline void SanitizeLook(Shared::Entities::PlayerLook &look) {
        for (float &value : look.facial) {
            value = std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : 0.5f;
        }
        if (look.itemCount > Shared::Entities::PlayerLook::kMaxItems) {
            look.itemCount = 0;
        }
    }

    // A mount of a known kind (0 ikran, 1 direhorse) at a finite place in the world, or none; the
    // riding state (a vector, then the mount's world matrix) only when every value is finite and sane.
    inline void SanitizeMount(Shared::Entities::PlayerMount &mount) {
        if (mount.type > 1 || !InWorld(mount.position) || !Within(mount.euler, 3, 1000.0f)) {
            mount.mounted     = 0;
            mount.type        = 0;
            mount.ridingKnown = 0;
            std::memset(mount.position, 0, sizeof(mount.position));
            std::memset(mount.euler, 0, sizeof(mount.euler));
        }
        if (!Within(mount.riding, std::size(mount.riding), kWorldExtent)) {
            mount.ridingKnown = 0;
            std::memset(mount.riding, 0, sizeof(mount.riding));
        }
    }

    // At most kMaxParts parts: the count goes into the game's description (C2).
    inline void SanitizeWeapon(Shared::Entities::PlayerWeapon &weapon) {
        weapon.partCount = static_cast<uint8_t>(std::min<size_t>(weapon.partCount, Shared::Entities::PlayerWeapon::kMaxParts));
    }
} // namespace AvatarMP::Game::RemoteChecks
