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
                Framework::Logging::GetLogger("AvatarMP")->info("Bot removed");
            }
            return;
        }
        if (!bot) {
            bot = replication->CreateEntity<Shared::Entities::PlayerEntity>();
            if (!bot) {
                return;
            }
            bot->nickname = "Bot";
            _botId        = bot->GetNetworkID();
            Framework::Logging::GetLogger("AvatarMP")->info("Bot created near {}", anchor->nickname);
        }
        // A 4 m circle around the player, once every 12 s, facing where it goes. The game is y-up.
        constexpr float kRadius = 4.0f;
        constexpr float kPeriod = 12.0f;
        const float angle       = static_cast<float>(std::fmod(Seconds(), kPeriod) / kPeriod * 2.0 * 3.14159265358979);
        bot->position           = anchor->position + glm::vec3(std::cos(angle) * kRadius, 0.0f, std::sin(angle) * kRadius);
        bot->velocity           = glm::vec3(-std::sin(angle), 0.0f, std::cos(angle)) * (kRadius * 2.0f * 3.14159265f / kPeriod);
        bot->rotation           = glm::angleAxis(angle + 3.14159265f / 2.0f, glm::vec3(0.0f, 1.0f, 0.0f));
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
