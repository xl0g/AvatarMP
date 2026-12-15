#include "remote_movement.h"

#include "core/trace.h"

#include <glm/glm.hpp>

namespace AvatarMP::Features::Player {
    const Framework::Utils::SnapshotBufferConfig &RemoteMovement::Config() {
        static const Framework::Utils::SnapshotBufferConfig config = [] {
            Framework::Utils::SnapshotBufferConfig c;
            c.adaptiveDelay      = false;
            c.interpDelayMs      = Shared::Sync::kMovementDelayMs;
            c.maxExtrapolationMs = Shared::Sync::kMovementExtrapolationMs;
            c.warpBase           = Shared::Sync::kMovementWarpBase;
            c.warpPerSpeed       = Shared::Sync::kMovementWarpPerSpeed;
            return c;
        }();
        return config;
    }

    void RemoteMovement::Push(const Shared::Sync::MovementSnapshot &sample, MafiaNet::Time takenAt) {
        using Policy = Shared::Sync::MovementSnapshotPolicy;
        std::lock_guard lock(_mutex);
        if (takenAt == 0 || (_haveLast && takenAt <= _lastAt)) {
            return;
        }
        // The buffer's own warp rule (it clears itself): noted, so the receiver snaps to the new pose
        // once (+0x30) instead of interpolating across the map. A change of kind is not a warp.
        if (_haveLast && _last.kind == sample.kind) {
            const float threshold = Config().warpBase + Config().warpPerSpeed * glm::length(Policy::Velocity(_last));
            const float jump      = glm::distance(Policy::Position(sample), Policy::Position(_last));
            if (jump > threshold) {
                _resetPending = true;
                ++_warps;
                Core::Trace("sync: movement stream warped %.1f m (past %.1f m): the buffer starts again, the character snaps", jump, threshold);
            }
        }
        _buffer.Push(sample, takenAt);
        _last        = sample;
        _lastAt      = takenAt;
        _lastArrival = MafiaNet::GetTime();
        _haveLast    = true;
    }

    bool RemoteMovement::Sample(MafiaNet::Time now, Feed &out) {
        std::lock_guard lock(_mutex);
        if (_buffer.Empty()) {
            return false;
        }
        const MafiaNet::Time renderAt = _buffer.RenderTime(now);
        if (!_buffer.Sample(renderAt ? renderAt : now, out.sample, &out.held)) {
            return false;
        }
        out.reset         = _resetPending;
        _resetPending     = false;
        out.latestKind    = _last.kind;
        out.latestAgeMs   = now > _lastArrival ? now - _lastArrival : 0;
        return true;
    }

    void RemoteMovement::Reset() {
        std::lock_guard lock(_mutex);
        _buffer.Clear();
        _haveLast     = false;
        _lastAt       = 0;
        _lastArrival  = 0;
        _resetPending = false;
    }
} // namespace AvatarMP::Features::Player
