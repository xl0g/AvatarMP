#pragma once

#include "shared/features/player/player_entity.h"

#include <utils/snapshot_buffer.h>

namespace AvatarMP::Core {
    // A player as this client knows it. Another player's poses are kept in a snapshot buffer and
    // shown a fixed delay behind the newest, blended between the two around that moment: the
    // character moves at the rate it was sampled, whatever the network delivers.
    class ClientPlayer final : public Shared::Entities::PlayerEntity {
      public:
        void OnDeserialized(bool transformUpdated) override;

        // The pose to show now; false while none has arrived.
        bool SamplePose(Framework::Utils::TransformSnapshot &pose);

        // Registers this class for the player type, in place of the shared one.
        static void Register();

      private:
        Framework::Utils::TransformSnapshotBuffer _poses {};
    };
} // namespace AvatarMP::Core
