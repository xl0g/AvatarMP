#pragma once

#include <integrations/server/instance.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <deque>
#include <string>
#include <vector>

namespace AvatarMP {
    class Server final: public Framework::Integrations::Server::Instance {
      public:
        void PostInit() override;
        void PreShutdown() override;
        void PostUpdate() override;

        void OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &info) override;
        void OnPlayerDisconnect(MafiaNet::PeerGuid guid) override;
        void OnChatMessage(uint64_t senderNetworkId, const std::string &text) override;
        void OnChatCommand(uint64_t senderNetworkId, const std::string &text, const std::string &command, const std::vector<std::string> &args) override;

      private:
        // Test stand-in for a second player, so remote players can be tried with one game running:
        // a server-owned avatar that replays the first player's own movement. None until asked
        // for: /bot follow replays it 3 s late; /bot record ... /bot stop records a path, which
        // /bot play then replays there and back again, the same every time; /bot off removes it.
        enum class BotMode {
            Follow,
            Play,
            Off,
        };
        void UpdateBot();
        void Say(const std::string &text);
        uint64_t _botId  = 0;
        BotMode _botMode = BotMode::Off;
        static constexpr double kBotDelaySeconds    = 3.0;
        static constexpr double kMaxRecordingSeconds = 120.0;
        struct TrailPose {
            double time;
            glm::vec3 position;
            glm::vec3 velocity;
            glm::quat rotation;
            uint8_t crouched;
            uint8_t airType;
            uint8_t traversal;
            uint8_t charged;
            uint16_t jumps;
        };
        std::deque<TrailPose> _botTrail;
        std::vector<TrailPose> _recording; // times from 0
        bool _recordingNow         = false;
        double _recordingStartedAt = 0.0;
        double _playStartedAt      = 0.0;

        void LogPlayerPositions();
    };
} // namespace AvatarMP
