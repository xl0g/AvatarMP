#pragma once

#include <integrations/server/instance.h>

namespace AvatarMP {
    class Server final: public Framework::Integrations::Server::Instance {
      public:
        void PostInit() override;
        void PreShutdown() override;

        void OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &info) override;
        void OnPlayerDisconnect(MafiaNet::PeerGuid guid) override;
        void OnChatMessage(uint64_t senderNetworkId, const std::string &text) override;
    };
} // namespace AvatarMP
