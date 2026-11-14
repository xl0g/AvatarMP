#include "server.h"

#include "shared/entities/player_entity.h"

#include <core_modules.h>
#include <logging/logger.h>
#include <networking/network_server.h>
#include <networking/rpc/chat_message.h>
#include <networking/replication/replication_manager.h>

#include <glm/gtc/quaternion.hpp>

#include <chrono>
#include <cmath>
#include <cstdlib>

namespace AvatarMP {
    void Server::PostInit() {
        Framework::Logging::GetLogger("AvatarMP")->info("Server ready");
    }

    void Server::PreShutdown() {
        Framework::Logging::GetLogger("AvatarMP")->info("Server shutting down");
    }

    namespace {
        Framework::Networking::Replication::ReplicationManager *Replication(Framework::Integrations::Server::Instance &server) {
            auto *net = server.GetNetworkingEngine()->GetNetworkServer();
            return net ? net->GetReplicationManager() : nullptr;
        }

        double Seconds() {
            return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }
    } // namespace

    void Server::PostUpdate() {
        UpdateBot();
        LogPlayerPositions();
    }

    void Server::UpdateBot() {
        auto *replication = Replication(*this);
        if (!replication || std::getenv("AVATARMP_NO_BOT")) {
            return;
        }
        // The first real player that has sent a position.
        Shared::Entities::PlayerEntity *anchor = nullptr;
        replication->ForEachEntity([&](Framework::Networking::Replication::NetworkEntity *entity) {
            auto *player = dynamic_cast<Shared::Entities::PlayerEntity *>(entity);
            if (!anchor && player && player->GetNetworkID() != _botId && player->ownerGUID != MafiaNet::UNASSIGNED_PEER_GUID && player->position != glm::vec3(0.0f)) {
                anchor = player;
            }
        });
        auto *bot = _botId ? dynamic_cast<Shared::Entities::PlayerEntity *>(replication->GetEntityByNetworkID(_botId)) : nullptr;
        if (!anchor) {
            if (bot) {
                replication->DestroyEntity(bot);
                _botId = 0;
                _botTrail.clear();
                Framework::Logging::GetLogger("AvatarMP")->info("Bot removed");
            }
            return;
        }
        // The bot replays the player's own movement a few seconds late: a real player's path,
        // speeds, stops and turns, on ground the player just walked.
        const double now = Seconds();
        if (_botTrail.empty() || _botTrail.back().position != anchor->position || _botTrail.back().rotation != anchor->rotation) {
            _botTrail.push_back({now, anchor->position, anchor->velocity, anchor->rotation});
        }
        const double replayAt = now - kBotDelaySeconds;
        while (_botTrail.size() > 1 && _botTrail[1].time <= replayAt) {
            _botTrail.pop_front();
        }
        if (!bot) {
            if (_botTrail.front().time > replayAt) {
                return; // not enough of the player's path yet
            }
            bot = replication->CreateEntity<Shared::Entities::PlayerEntity>();
            if (!bot) {
                return;
            }
            bot->nickname = "Bot";
            _botId        = bot->GetNetworkID();
            Framework::Logging::GetLogger("AvatarMP")->info("Bot created near {}", anchor->nickname);
        }
        const auto &pose = _botTrail.front();
        bot->position = pose.position;
        bot->velocity = pose.velocity;
        bot->rotation = pose.rotation;
    }

    void Server::LogPlayerPositions() {
        static double last = 0.0;
        const double now   = Seconds();
        auto *replication  = Replication(*this);
        if (!replication || now - last < 5.0) {
            return;
        }
        last = now;
        replication->ForEachEntity([&](Framework::Networking::Replication::NetworkEntity *entity) {
            auto *player = dynamic_cast<Shared::Entities::PlayerEntity *>(entity);
            if (player && player->GetNetworkID() != _botId) {
                Framework::Logging::GetLogger("AvatarMP")->debug("{} at {:.2f} {:.2f} {:.2f}", player->nickname, player->position.x, player->position.y, player->position.z);
            }
        });
    }

    void Server::OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &info) {
        // The connection's avatar: the Framework finishes the connection once it has a viewer.
        auto *net         = GetNetworkingEngine()->GetNetworkServer();
        auto *replication = net ? net->GetReplicationManager() : nullptr;
        if (!replication) {
            return;
        }
        auto *player = replication->CreateEntity<Shared::Entities::PlayerEntity>();
        if (!player) {
            Framework::Logging::GetLogger("AvatarMP")->error("Could not create the avatar of {}", info.nickname);
            return;
        }
        player->ownerGUID   = info.guid;
        player->nickname    = info.nickname;
        player->playerIndex = info.playerIndex;
        replication->SetViewer(info.guid, player);
        Framework::Logging::GetLogger("AvatarMP")->info("{} joined", info.nickname);
    }

    void Server::OnChatMessage(uint64_t senderNetworkId, const std::string &text) {
        // Every line goes to everyone, under its author's nickname.
        auto *net         = GetNetworkingEngine()->GetNetworkServer();
        auto *replication = net ? net->GetReplicationManager() : nullptr;
        auto *player      = replication ? dynamic_cast<Shared::Entities::PlayerEntity *>(replication->GetEntityByNetworkID(senderNetworkId)) : nullptr;
        Framework::Networking::RPC::ChatMessage message;
        message.author = player ? player->nickname : "?";
        message.text   = text;
        net->BroadcastRPC(message);
        Framework::Logging::GetLogger("Chat")->info("{}: {}", message.author, text);
    }

    void Server::OnPlayerDisconnect(MafiaNet::PeerGuid guid) {
        Framework::Logging::GetLogger("AvatarMP")->info("Player disconnected");
    }
} // namespace AvatarMP
