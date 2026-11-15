#include "client_player.h"

#include <mafianet/get_time.h>
#include <networking/replication/entity_registry.h>

namespace AvatarMP::Core {
    namespace {
        // A fixed delay of a few network updates. An adaptive one grows while a player stands
        // still (idle poses are only refreshed every half second) and then leaves the character
        // trailing behind once it moves again (learnt on MafiaMP).
        const Framework::Utils::SnapshotBufferConfig &PoseConfig() {
            static const Framework::Utils::SnapshotBufferConfig config = [] {
                Framework::Utils::SnapshotBufferConfig c;
                c.adaptiveDelay = false;
                c.interpDelayMs = 100.0f;
                return c;
            }();
            return config;
        }
    } // namespace

    void ClientPlayer::OnDeserialized(bool transformUpdated) {
        if (!transformUpdated) {
            return;
        }
        if (_poses.Empty()) {
            _poses = Framework::Utils::TransformSnapshotBuffer(&PoseConfig());
        }
        _poses.Push({position, velocity, rotation}, GetLastTransformTime());
    }

    bool ClientPlayer::SamplePose(Framework::Utils::TransformSnapshot &pose) {
        if (_poses.Empty()) {
            return false;
        }
        return _poses.Sample(_poses.RenderTime(MafiaNet::GetTime()), pose);
    }

    void ClientPlayer::Register() {
        Framework::Networking::Replication::EntityRegistry::Get().Register<ClientPlayer>(Shared::Entities::PlayerEntity::kTypeName);
    }
} // namespace AvatarMP::Core
