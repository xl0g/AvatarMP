#include "server.h"

#include "shared/entities/player_entity.h"

#include <core_modules.h>
#include <logging/logger.h>
#include <networking/network_server.h>
#include <networking/rpc/chat_message.h>
#include <networking/replication/replication_manager.h>

namespace AvatarMP {
    void Server::PostInit() {
        Framework::Logging::GetLogger("AvatarMP")->info("Server ready");
    }

    void Server::PreShutdown() {
        Framework::Logging::GetLogger("AvatarMP")->info("Server shutting down");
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
