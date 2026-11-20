#include "player.h"

#include "player_service.h"

#include "core/application.h"
#include "core/trace.h"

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
        _notedLook              = look;
        _notedHealth            = health;
        if (auto *service = Service()) {
            service->NotifyStreamedIn(GetNetworkID(), nickname, _isLocal, look, health, position);
        }
    }

    void Player::OnDeserialized(bool transformUpdated) {
        // Who owns it arrives after its construction: our own avatar can first look like another
        // player's (a character was made for it, at 0 0 0, 2026-11-21). Once it turns out ours, the
        // service is told it left: its jobs are cancelled, its character (if made) goes.
        if (!_isLocal) {
            auto *replication = Framework::CoreModules::GetReplication();
            if (replication && ownerGUID == replication->GetMyGUID()) {
                _isLocal = true;
                if (auto *service = Service()) {
                    Core::Trace("player: %llu (%s) turned out to be our own avatar", static_cast<unsigned long long>(GetNetworkID()), nickname.c_str());
                    service->NotifyStreamedOut(GetNetworkID(), false);
                }
            }
        }
        // Diffing replicated state on apply (project_architecture.md 5.1): the service hears a
        // change once, as a copy, and never reads this replica from its own thread.
        if (!_isLocal && (!(look == _notedLook) || health != _notedHealth)) {
            _notedLook   = look;
            _notedHealth = health;
            if (auto *service = Service()) {
                service->NotifyState(GetNetworkID(), look, health);
            }
        }
        if (!transformUpdated) {
            return;
        }
        if (_poses.Empty()) {
            _poses = Framework::Utils::TransformSnapshotBuffer(&PoseConfig());
        }
        _poses.Push({position, velocity, rotation}, GetLastTransformTime());
    }

    void Player::DeallocReplica(MafiaNet::Connection_RM3 *sourceConnection) {
        if (auto *service = Service()) {
            service->NotifyStreamedOut(GetNetworkID(), _isLocal);
        }
        // Deletes this: nothing after it.
        Shared::Entities::PlayerEntity::DeallocReplica(sourceConnection);
    }

    bool Player::SamplePose(Framework::Utils::TransformSnapshot &pose) {
        if (_poses.Empty()) {
            return false;
        }
        return _poses.Sample(_poses.RenderTime(MafiaNet::GetTime()), pose);
    }
} // namespace AvatarMP::Features::Player
