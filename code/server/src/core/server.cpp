#include "server.h"

#include <logging/logger.h>

namespace AvatarMP {
    void Server::PostInit() {
        Framework::Logging::GetLogger("AvatarMP")->info("Server ready");
    }

    void Server::PreShutdown() {
        Framework::Logging::GetLogger("AvatarMP")->info("Server shutting down");
    }

    void Server::OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &info) {
        Framework::Logging::GetLogger("AvatarMP")->info("Player connected");
    }

    void Server::OnPlayerDisconnect(MafiaNet::PeerGuid guid) {
        Framework::Logging::GetLogger("AvatarMP")->info("Player disconnected");
    }
} // namespace AvatarMP
