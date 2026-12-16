#include "player_module.h"
#include "player_policy.h"

#include "core/server.h"
#include "features/bot/bot_module.h"
#include "features/player/presentation_relay.h"
#include "features/recording/recording_service.h"
#include "features/security/security_module.h"
#include "features/security/server_player.h"

#include "shared/rpc/animation_state.h"
#include "shared/rpc/client_version.h"
#include "shared/rpc/set_look.h"

#include <logging/logger.h>
#include <networking/network_server.h>
#include <networking/replication/replication_manager.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace AvatarMP::Features::Player {
    using Policy::SanitizedLook;
    using Policy::ValidAnimation;

    PlayerModule::PlayerModule(Server &server, Bot::BotModule &bot, Recording::RecordingService &recording): _server(server), _bot(bot), _recording(recording) {}

    void PlayerModule::ConfigureStreaming() {
        // Players stream within PlayerEntity::kStreamRange of each other (set on every avatar and on
        // the bot), with a margin before they stream out again.
        if (auto *replication = Replication(_server)) {
            replication->SetInterestStreamOutMargin(Shared::Entities::PlayerEntity::kStreamOutMargin);
            // A player's transform carries their movement sample (docs/design/sync.md), sampled by the
            // receivers 100 ms behind and handed to their game once a server tick (about 30 Hz): 30 Hz up
            // close is all they use, 20 Hz to 150 m, 10 Hz beyond (KCDC's bands for its humans).
            Framework::Networking::Replication::SerializeRateBands bands;
            bands.nearDistance   = 50.0f;
            bands.nearIntervalMs = 33;
            bands.midDistance    = 150.0f;
            bands.midIntervalMs  = 50;
            bands.farIntervalMs  = 100;
            replication->SetSerializeRateBands(Shared::Entities::PlayerEntity::kTypeName, bands);
            Framework::Logging::GetLogger("AvatarMP")->info("Players stream within {:.0f} m (out past {:.0f} m)", Shared::Entities::PlayerEntity::kStreamRange,
                Shared::Entities::PlayerEntity::kStreamRange + Shared::Entities::PlayerEntity::kStreamOutMargin);
        }
        else {
            Framework::Logging::GetLogger("AvatarMP")->warn("No replication manager at PostInit: the stream-out margin is not set");
        }
    }

    void PlayerModule::RegisterRpcs() {
        // Each player's animation variables go to the others who have that player streamed in, as they
        // are (lossy and in order per part, each part on its own channel: a newer one replaces a lost
        // one, and all of them come twice a second; PresentationRelay).
        // The handlers run on the packet thread: they relay at once, and hand what the bot needs to
        // the tick thread (PostToTick).
        using Framework::Networking::Sender;
        if (auto *net = _server.GetNetworkingEngine()->GetNetworkServer()) {
            // The client's build, told before and after it joins: the version gate (SecurityModule).
            net->RegisterRPC<Shared::RPC::ClientVersion>([this](const Shared::RPC::ClientVersion &payload, Sender sender, EntityWorld &) {
                _server.GetSecurity().OnClientVersion(sender.Guid(), {payload.protocol, payload.release});
            });
            net->RegisterRPC<Shared::RPC::AnimationState>([this, net](const Shared::RPC::AnimationState &payload, Sender sender, EntityWorld &) {
                const uint64_t senderId = sender.Avatar();
                if (!senderId || payload.data.empty()) {
                    return;
                }
                auto &security = _server.GetSecurity();
                if (payload.part > 3 || !ValidAnimation(payload.part, payload.data)) {
                    security.Reject(sender.Guid(), Security::Budget::Animation0, "malformed");
                    return;
                }
                if (!security.Allow(sender.Guid(), static_cast<Security::Budget>(static_cast<int>(Security::Budget::Animation0) + payload.part))
                    || !security.Allow(sender.Guid(), Security::Budget::AnimationBytes, static_cast<double>(payload.data.size()))) {
                    return;
                }
                Shared::RPC::AnimationState relayed;
                relayed.playerId = senderId;
                relayed.part     = payload.part; // 2: movement block, 3: extra state blocks
                relayed.data     = payload.data;
                _server.GetPresentationRelay().Relay(relayed, sender.Guid());
                _recording.NotifyAnimationState(senderId, relayed.part, relayed.data);
                if (_bot.WantsAnimation(senderId, relayed.part)) {
                    _server.PostToTick([this, senderId, part = relayed.part, data = payload.data]() {
                        _bot.OnAnimationState(senderId, part, data);
                    });
                }
            });
            // A player's look from the appearance editor: the latest one is put on their avatar by
            // the tick, at most once a second (each one rebuilds the character on every client).
            net->RegisterRPC<Shared::RPC::SetLook>([this](const Shared::RPC::SetLook &payload, Sender sender, EntityWorld &) {
                if (!sender.Avatar() || !_server.GetSecurity().Allow(sender.Guid(), Security::Budget::SetLook)) {
                    return;
                }
                std::lock_guard lock(_looksMutex);
                _pendingLooks[sender.Avatar()] = SanitizedLook(payload.look);
            });
        }
    }

    void PlayerModule::ApplyLooks() {
        auto *replication = Replication(_server);
        if (!replication) {
            return;
        }
        const double now = Seconds();
        std::erase_if(_lookAppliedAt, [&](const auto &entry) {
            return now - entry.second > 10.0;
        });
        std::map<uint64_t, Shared::Entities::PlayerLook> due;
        {
            std::lock_guard lock(_looksMutex);
            for (auto it = _pendingLooks.begin(); it != _pendingLooks.end();) {
                if (now - _lookAppliedAt[it->first] < 1.0) {
                    ++it;
                    continue;
                }
                due.insert(*it);
                it = _pendingLooks.erase(it);
            }
        }
        for (const auto &[id, look] : due) {
            _lookAppliedAt[id]        = now;
            const std::string account = _server.GetSecurity().AccountOf(id);
            auto player               = replication->GetWorld().Write<Shared::Entities::PlayerEntity>(id);
            if (!player) {
                continue;
            }
            player->look = look;
            player->ForceState();
            if (!account.empty()) {
                std::lock_guard lock(_looksMutex);
                _looks[account] = look;
            }
            Framework::Logging::GetLogger("AvatarMP")->info("{} changed their look ({}, {} items)", player->nickname, look.isMale ? "male" : "female", look.itemCount);
        }
    }

    void PlayerModule::OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &info, Framework::Networking::Replication::World &world) {
        // The connection's avatar: the Framework finishes the connection once it has a viewer.
        auto *replication = Replication(_server);
        if (!replication) {
            return;
        }
        auto player = world.Create<Shared::Entities::PlayerEntity>();
        if (!player) {
            Framework::Logging::GetLogger("AvatarMP")->error("Could not create the avatar of {}", info.nickname);
            return;
        }
        if (!dynamic_cast<Security::ServerPlayer *>(&*player)) {
            Framework::Logging::GetLogger("Security")->error("{}'s avatar is not a ServerPlayer: their movement, health and fields go unchecked", info.nickname);
        }
        player->ownerGUID   = info.guid;
        player->nickname    = info.nickname;
        player->playerIndex = info.playerIndex;
        // Its reach as the connection's viewer and its own range as an entity others see.
        player->streaming.range = Shared::Entities::PlayerEntity::kStreamRange;
        // Their look from last time, by their proven account (a nickname is anyone's to take).
        if (!info.accountId.empty()) {
            std::lock_guard lock(_looksMutex);
            if (const auto it = _looks.find(info.accountId); it != _looks.end()) {
                player->look = it->second;
            }
        }
        _server.GetSecurity().OnPlayerConnect(player.Id(), info.guid, info.accountId, info.nickname);
        replication->SetViewer(info.guid, player);
        _server.EmitPlayerEvent("playerConnect", player.Id());
        // The accountId is what server.json "admins" and "editors" list.
        Framework::Logging::GetLogger("AvatarMP")->info("Player {} joined (account {})", info.nickname, info.accountId.empty() ? "none" : info.accountId);
    }

    void PlayerModule::OnPlayerDisconnect(MafiaNet::PeerGuid, Framework::Networking::Replication::World &) {
        Framework::Logging::GetLogger("AvatarMP")->info("Player disconnected");
    }

    void PlayerModule::LogPositions() {
        const double now  = Seconds();
        auto *replication = Replication(_server);
        if (!replication || now - _lastPositionsLog < 5.0) {
            return;
        }
        _lastPositionsLog = now;
        replication->GetWorld().ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
            if (player.Id() != _bot.Id()) {
                Framework::Logging::GetLogger("AvatarMP")->debug("{} at {:.2f} {:.2f} {:.2f}", player->nickname, player->position.x, player->position.y, player->position.z);
            }
        });
    }

    void PlayerModule::UpdateInfo() {
        const double now  = Seconds();
        auto *replication = Replication(_server);
        if (!replication || now - _lastInfo < 2.0) {
            return;
        }
        _lastInfo = now;
        std::vector<std::string> names;
        replication->GetWorld().ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
            if (player->ownerGUID != MafiaNet::UNASSIGNED_PEER_GUID) { // not the bots, not replays
                names.push_back(player->nickname);
            }
        });
        std::lock_guard lock(_infoMutex);
        _infoPlayers = std::move(names);
    }

    std::vector<std::string> PlayerModule::PlayersOnline() const {
        std::lock_guard lock(_infoMutex);
        return _infoPlayers;
    }
} // namespace AvatarMP::Features::Player
