#include "player.h"

#include "player_service.h"

#include "core/application.h"
#include "core/trace.h"
#include "game/guest_movement.h"

#include <core_modules.h>
#include <mafianet/get_time.h>
#include <networking/replication/replication_manager.h>

namespace AvatarMP::Features::Player {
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

        PlayerService *Service() {
            return Core::gApplication ? &Core::gApplication->GetPlayerService() : nullptr;
        }
    } // namespace

    void Player::OnConstructed() {
        auto *replication = Framework::CoreModules::GetReplication();
        _isLocal                = replication && ownerGUID == replication->GetMyGUID();
        // What construction carried of a sample is not stamped (no transform time): the first update is.
        DiscardReceivedMovement();
        _notedLook              = look;
        _notedHealth            = health;
        _notedMounted           = mount.mounted;
        _notedMountType         = mount.type;
        if (auto *service = Service()) {
            service->NotifyStreamedIn(GetNetworkID(), nickname, _isLocal, look, health, mount, position, _isLocal ? nullptr : _movement);
        }
    }

    void Player::OnDeserialized(bool transformUpdated) {
        if (!_isLocal && (!(look == _notedLook) || health != _notedHealth || mount.mounted != _notedMounted || (mount.mounted && mount.type != _notedMountType))) {
            _notedLook      = look;
            _notedHealth    = health;
            _notedMounted   = mount.mounted;
            _notedMountType = mount.type;
            if (auto *service = Service()) {
                service->NotifyState(GetNetworkID(), look, health, mount);
            }
        }
        if (!transformUpdated) {
            return;
        }
        // A new movement sample: into the movement stream, at the time its owner took it.
        const bool newSample = TakeReceivedMovement();
        if (newSample && !_isLocal && Game::ValidMovementBlock(movement.kind, movement.packed.data(), movement.size)) {
            Shared::Sync::MovementSnapshot sample;
            sample.kind     = movement.kind;
            sample.size     = movement.size;
            sample.velocity = velocity;
            sample.yaw      = Shared::Entities::HeadingOf(rotation);
            sample.packed   = movement.packed;
            _movement->Push(sample, movementTakenAt);
        }
        // The pose on the same clock as the movement when there is one (one clock per body), else the
        // transform's own time.
        const MafiaNet::Time poseTime = movement.kind && movementTakenAt ? movementTakenAt : GetLastTransformTime();
        if (_poses.Empty()) {
            _poses = Framework::Utils::TransformSnapshotBuffer(&PoseConfig());
        }
        _poses.Push({position, velocity, rotation}, poseTime);
        if (!_isLocal && Core::gApplication) {
            Core::gApplication->GetSyncProbe().OnOwnerPose(GetNetworkID(), nickname, static_cast<double>(poseTime), position);
        }
    }

    void Player::DeallocReplica(MafiaNet::Connection_RM3 *sourceConnection) {
        if (auto *service = Service()) {
            service->NotifyStreamedOut(GetNetworkID(), _isLocal);
        }
        if (Core::gApplication) {
            Core::gApplication->GetSyncProbe().Forget(GetNetworkID());
        }
        Reset();
        // Deletes this: nothing after it.
        Shared::Entities::PlayerEntity::DeallocReplica(sourceConnection);
    }

    void Player::MarkLocal() {
        if (_isLocal) {
            return;
        }
        _isLocal = true;
        Reset();
        Core::Trace("player: %llu (%s) is our own avatar: no character for it", static_cast<unsigned long long>(GetNetworkID()), nickname.c_str());
        if (auto *service = Service()) {
            service->NotifyStreamedOut(GetNetworkID(), false);
        }
        if (Core::gApplication) {
            Core::gApplication->GetSyncProbe().Forget(GetNetworkID());
        }
    }

    void Player::Reset() {
        _poses = Framework::Utils::TransformSnapshotBuffer(&PoseConfig());
        _movement->Reset();
    }

    bool Player::SamplePose(Framework::Utils::TransformSnapshot &pose) {
        if (_poses.Empty()) {
            return false;
        }
        return _poses.Sample(_poses.RenderTime(MafiaNet::GetTime()), pose);
    }
} // namespace AvatarMP::Features::Player
