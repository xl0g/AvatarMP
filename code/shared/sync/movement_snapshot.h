#pragma once

#include "movement_layout.h"

#include <glm/glm.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

// One remote player's movement sample as the receiver buffers it (docs/design/sync.md): the owner's
// movement block (packed, shared/sync/movement_layout.h) together with the owner's velocity and yaw
// from the same transform tick, so position, heading and block all come from one sample on one
// clock. The policy below is what Framework::Utils::SnapshotBuffer needs to blend and extrapolate
// it. Pure (glm only).
namespace AvatarMP::Shared::Sync {
    // The receiver's fixed presentation delay and its buffer tuning, shared by every remote player
    // and by every kind (on foot, riding, flying): one clock per body.
    //  - 100 ms fixed (not adaptive): an adaptive delay grows during the idle refreshes (500 ms) and
    //    then trails after a stop (docs/design/kcdc_study.md section 3).
    //  - 50 ms extrapolation cap, so a stop does not run the body past where it stopped (KCDC).
    //  - warp past 8 m + 4 m per m/s: a teleport, the buffer clears and the receiver snaps (+0x30).
    inline constexpr float kMovementDelayMs         = 100.0f;
    inline constexpr float kMovementExtrapolationMs = 50.0f;
    inline constexpr float kMovementWarpBase        = 8.0f;
    inline constexpr float kMovementWarpPerSpeed    = 4.0f;

    struct MovementSnapshot {
        uint8_t kind = 0; // MoveKind
        uint8_t size = 0; // packed bytes, the kind's layout size
        glm::vec3 velocity {0.0f}; // owner's, m/s
        float yaw = 0.0f;          // owner's transform heading (radians, about the up axis)
        std::array<uint8_t, kMaxPackedMovement> packed {};
    };

    // a + (b - a) * t, the short way round (radians).
    inline float LerpAngle(float a, float b, float t) {
        float d = b - a;
        d -= 6.2831853f * std::floor((d + 3.14159265f) / 6.2831853f);
        return a + d * t;
    }

    inline glm::vec3 ReadVec3(const MovementSnapshot &s, size_t at) {
        float v[3];
        std::memcpy(v, s.packed.data() + at, sizeof(v));
        return {v[0], v[1], v[2]};
    }

    inline void WriteVec3(MovementSnapshot &s, size_t at, const glm::vec3 &value) {
        const float v[3] {value.x, value.y, value.z};
        std::memcpy(s.packed.data() + at, v, sizeof(v));
    }

    inline float ReadFloat(const MovementSnapshot &s, size_t at) {
        float v;
        std::memcpy(&v, s.packed.data() + at, sizeof(v));
        return v;
    }

    inline void WriteFloat(MovementSnapshot &s, size_t at, float value) {
        std::memcpy(s.packed.data() + at, &value, sizeof(value));
    }

    struct MovementSnapshotPolicy {
        static glm::vec3 Position(const MovementSnapshot &s) {
            const KindLayout *layout = LayoutOf(s.kind);
            return layout && layout->riderAt != kNoField ? ReadVec3(s, layout->riderAt) : glm::vec3(0.0f);
        }

        static glm::vec3 Velocity(const MovementSnapshot &s) {
            return s.velocity;
        }

        // Positions (rider or on-foot, mount), the angles (on-foot heading and look, mount euler) and
        // the transform's velocity and yaw are interpolated; every other field (stance, flags,
        // counters, states) is held at the earlier sample, as the owner had it then. Across a kind
        // change nothing is blended: the earlier sample until the later one is reached.
        static MovementSnapshot Blend(const MovementSnapshot &a, const MovementSnapshot &b, float alpha, float /*spanMs*/) {
            if (a.kind != b.kind || a.size != b.size) {
                return alpha >= 1.0f ? b : a;
            }
            const KindLayout *layout = LayoutOf(a.kind);
            MovementSnapshot out     = a;
            out.velocity             = glm::mix(a.velocity, b.velocity, alpha);
            out.yaw                  = LerpAngle(a.yaw, b.yaw, alpha);
            if (!layout) {
                return out;
            }
            for (const size_t at : {layout->riderAt, layout->mountAt}) {
                if (at != kNoField) {
                    WriteVec3(out, at, glm::mix(ReadVec3(a, at), ReadVec3(b, at), alpha));
                }
            }
            if (layout->eulerAt != kNoField) {
                for (size_t i = 0; i < 3; ++i) {
                    const size_t at = layout->eulerAt + i * 4;
                    WriteFloat(out, at, LerpAngle(ReadFloat(a, at), ReadFloat(b, at), alpha));
                }
            }
            if (layout->headingAt != kNoField) {
                WriteFloat(out, layout->headingAt, LerpAngle(ReadFloat(a, layout->headingAt), ReadFloat(b, layout->headingAt), alpha));
            }
            if (layout->lookAt != kNoField) {
                for (size_t i = 0; i < 2; ++i) {
                    const size_t at = layout->lookAt + i * 4;
                    WriteFloat(out, at, LerpAngle(ReadFloat(a, at), ReadFloat(b, at), alpha));
                }
            }
            return out;
        }

        // Past the newest sample (a late packet): the positions carried on along the owner's velocity
        // (the buffer caps the time at kMovementExtrapolationMs); the rest held.
        static MovementSnapshot Extrapolate(const MovementSnapshot &newest, float dtSeconds) {
            MovementSnapshot out     = newest;
            const KindLayout *layout = LayoutOf(newest.kind);
            if (!layout) {
                return out;
            }
            for (const size_t at : {layout->riderAt, layout->mountAt}) {
                if (at != kNoField) {
                    WriteVec3(out, at, ReadVec3(newest, at) + newest.velocity * dtSeconds);
                }
            }
            return out;
        }
    };
} // namespace AvatarMP::Shared::Sync
