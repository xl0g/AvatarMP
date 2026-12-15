#pragma once

#include <utils/snapshot_buffer.h>

namespace AvatarMP::Features::Player {
    // The SnapshotBuffer config of remote players' poses (Player::OnDeserialized), header only so
    // AvatarMPTests checks the buffer as we configure it (code/tests/snapshot_buffer_ut.h).
    // A fixed delay of a few network updates. An adaptive one grows while a player stands
    // still (idle poses are only refreshed every half second) and then leaves the character
    // trailing behind once it moves again (learnt on MafiaMP).
    inline const Framework::Utils::SnapshotBufferConfig &PoseConfig() {
        static const Framework::Utils::SnapshotBufferConfig config = [] {
            Framework::Utils::SnapshotBufferConfig c;
            c.adaptiveDelay = false;
            c.interpDelayMs = 100.0f;
            return c;
        }();
        return config;
    }
} // namespace AvatarMP::Features::Player
