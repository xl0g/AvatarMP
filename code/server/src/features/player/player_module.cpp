#include "player_module.h"

#include "core/server.h"
#include "features/bot/bot_module.h"
#include "features/recording/recording_service.h"

#include "shared/rpc/animation_state.h"
#include "shared/rpc/set_look.h"

#include <logging/logger.h>
#include <networking/network_server.h>
#include <networking/replication/replication_manager.h>

namespace AvatarMP::Features::Player {
    PlayerModule::PlayerModule(Server &server, Bot::BotModule &bot, Recording::RecordingService &recording): _server(server), _bot(bot), _recording(recording) {}

    void PlayerModule::ConfigureStreaming() {
        // Players stream within PlayerEntity::kStreamRange of each other (set on every avatar and on
        // the bot), with a margin before they stream out again.
        if (auto *replication = Replication(_server)) {
            replication->SetInterestStreamOutMargin(Shared::Entities::PlayerEntity::kStreamOutMargin);
            Framework::Logging::GetLogger("AvatarMP")->info("Players stream within {:.0f} m (out past {:.0f} m)", Shared::Entities::PlayerEntity::kStreamRange,
                Shared::Entities::PlayerEntity::kStreamRange + Shared::Entities::PlayerEntity::kStreamOutMargin);
        }
        else {
            Framework::Logging::GetLogger("AvatarMP")->warn("No replication manager at PostInit: the stream-out margin is not set");
        }
    }

    void PlayerModule::RegisterRpcs() {
        // Each player's animation variables go to everyone else, as they are (lossy and in order:
        // a newer one replaces a lost one, and all of them come twice a second).
        // The handlers run on the packet thread: they relay at once, and hand what the bot needs to
        // the tick thread (PostToTick).
        using Framework::Networking::Sender;
        if (auto *net = _server.GetNetworkingEngine()->GetNetworkServer()) {
            net->RegisterRPC<Shared::RPC::AnimationState>([this, net](const Shared::RPC::AnimationState &payload, Sender sender, EntityWorld &) {
                const uint64_t senderId = sender.Avatar();
                if (!senderId || payload.data.empty()) {
                    return;
                }
                Shared::RPC::AnimationState relayed;
                relayed.playerId = senderId;
                relayed.part     = payload.part > 3 ? 0 : payload.part; // 2: movement block, 3: extra state blocks
                relayed.data     = payload.data;
                net->BroadcastRPC(relayed, MafiaNet::Priority::High, MafiaNet::Reliability::UnreliableSequenced, sender.Connection(), Framework::Networking::Channel::Presentation);
                _recording.NotifyAnimationState(senderId, relayed.part, relayed.data);
                if (_bot.WantsAnimation(senderId, relayed.part)) {
                    _server.PostToTick([this, senderId, part = relayed.part, data = payload.data]() {
                        _bot.OnAnimationState(senderId, part, data);
                    });
                }
            });
            // A player's look from the appearance editor: kept, and sent to everyone.
            net->RegisterRPC<Shared::RPC::SetLook>([this](const Shared::RPC::SetLook &payload, Sender sender, EntityWorld &world) {
                auto player = world.Write<Shared::Entities::PlayerEntity>(sender.Avatar());
                if (!player) {
                    return;
                }
                player->look       = payload.look;
                player->look.known = 1;
                {
                    std::lock_guard lock(_looksMutex);
                    _looks[player->nickname] = player->look;
                }
                player->ForceState();
                Framework::Logging::GetLogger("AvatarMP")->info("{} changed their look ({}, {} items)", player->nickname, player->look.isMale ? "male" : "female", player->look.itemCount);
            });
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
        player->ownerGUID   = info.guid;
        player->nickname    = info.nickname;
        player->playerIndex = info.playerIndex;
        // Its reach as the connection's viewer and its own range as an entity others see.
        player->streaming.range = Shared::Entities::PlayerEntity::kStreamRange;
        // Their look from last time.
        {
            std::lock_guard lock(_looksMutex);
            if (const auto it = _looks.find(info.nickname); it != _looks.end()) {
                player->look = it->second;
            }
        }
        replication->SetViewer(info.guid, player);
        _server.EmitPlayerEvent("playerConnect", player.Id());
        Framework::Logging::GetLogger("AvatarMP")->info("{} joined", info.nickname);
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
