#pragma once

#include "shared/features/player/player_entity.h"

#include <utils/snapshot_buffer.h>

namespace AvatarMP::Features::Player {
    // A player as this client knows it: the client half of Shared::Entities::PlayerEntity.
    // Owner (our own avatar): the Application captures our character upstream (SyncPlayers); nothing
    // here touches it. Remote: its native character exists exactly while this replica does. The
    // Replica3 hooks below only tell the PlayerService (streamed in, state, streamed out); the
    // service makes and removes the character on the game's server thread. Native objects are never
    // touched from here.
    // Another player's poses are kept in a snapshot buffer and shown a fixed delay behind the newest,
    // blended between the two around that moment: the character moves at the rate it was sampled,
    // whatever the network delivers.
    class Player final : public Shared::Entities::PlayerEntity {
      public:
        void OnConstructed() override;
        void OnDeserialized(bool transformUpdated) override;
        void DeallocReplica(MafiaNet::Connection_RM3 *sourceConnection) override;

        // The pose to show now; false while none has arrived.
        bool SamplePose(Framework::Utils::TransformSnapshot &pose);

        // Our own avatar, as the shell finds it each frame (ownership arrives after construction, and
        // the owner never gets its own entity's updates): told to the service once.
        void MarkLocal();

        bool IsLocalPlayer() const {
            return _isLocal;
        }

      private:
        Framework::Utils::TransformSnapshotBuffer _poses {};
        bool _isLocal = false;
        // What the service was last told (it only hears changes).
        Shared::Entities::PlayerLook _notedLook {};
        float _notedHealth = -2.0f;
        // Only whether it rides, and on what (the mount adapter's input; the pose is not needed).
        uint8_t _notedMounted   = 0;
        uint8_t _notedMountType = 0;
    };
} // namespace AvatarMP::Features::Player
