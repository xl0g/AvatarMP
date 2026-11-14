#pragma once

#include <integrations/server/instance.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <deque>

namespace AvatarMP {
    class Server final: public Framework::Integrations::Server::Instance {
      public:
        void PostInit() override;
        void PreShutdown() override;
        void PostUpdate() override;

        void OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &info) override;
        void OnPlayerDisconnect(MafiaNet::PeerGuid guid) override;
        void OnChatMessage(uint64_t senderNetworkId, const std::string &text) override;

      private:
        // Test stand-in for a second player: a server-owned avatar circling the first player, so
        // remote players can be tried with one game running. Off with AVATARMP_NO_BOT set.
        void UpdateBot();
        uint64_t _botId = 0;
        // The player's poses, replayed by the bot this many seconds late.
        static constexpr double kBotDelaySeconds = 3.0;
        struct TrailPose {
            double time;
            glm::vec3 position;
            glm::vec3 velocity;
            glm::quat rotation;
        };
        std::deque<TrailPose> _botTrail;

        void LogPlayerPositions();
    };
} // namespace AvatarMP
