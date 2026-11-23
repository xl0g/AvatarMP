#pragma once

#include <integrations/server/instance.h>
#include <networking/replication/world.h>

#include "shared/features/player/player_entity.h"
#include "features/bot/bot_module.h"
#include "features/recording/recording_service.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <array>
#include <string>
#include <vector>

namespace AvatarMP {
    using EntityWorld = Framework::Networking::Replication::World;

    class Server final: public Framework::Integrations::Server::Instance {
      public:
        void PostInit() override;
        void PreShutdown() override;
        void PostUpdate() override;

        // Called on the packet thread (Framework 41+, docs/migrating_to_the_packet_thread.md).
        void OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &info, EntityWorld &world) override;
        void OnPlayerDisconnect(MafiaNet::PeerGuid guid, EntityWorld &world) override;
        void OnChatMessage(uint64_t senderNetworkId, const std::string &text, EntityWorld &world) override;
        void OnChatCommand(uint64_t senderNetworkId, const std::string &text, const std::string &command, const std::vector<std::string> &args, EntityWorld &world) override;

        // The bot, the test commands and the chat commands keep their state on the tick thread. What
        // the packet thread (RPC handlers, the On* overrides above) has for them is queued here and
        // run at the start of the next PostUpdate.
        void PostToTick(std::function<void()> task);

      private:
        void RunTickTasks();
        std::mutex _tickTasksMutex;
        std::vector<std::function<void()>> _tickTasks;
        // A chat command (or a test "bot" line), on the tick thread.
        void HandleCommand(uint64_t senderNetworkId, const std::string &command, const std::vector<std::string> &args);

        // Test control from this machine only (POST /avatarmp/test): commands run on the next update.
        //   "bot <args>" as /bot; "items <32 hex> ..." the bot wears these items (its look, else the
        //   player's); "items" alone back to the player's.
        std::mutex _testMutex;
        std::vector<std::string> _testCommands;
        void RunTestCommands();
        void Say(const std::string &text);
        // Players' looks, by nickname, kept while the server runs (packet thread: SetLook, connects).
        std::mutex _looksMutex;
        std::map<std::string, Shared::Entities::PlayerLook> _looks;

        std::unique_ptr<Features::Bot::BotModule> _bot;

        // Every real player's session on disk, and replays of them (rec ...).
        std::unique_ptr<Features::Recording::RecordingService> _recordingService;

        void LogPlayerPositions();
        // For the launcher's server list (GET /avatarmp on the HTTP API port): who is playing,
        // refreshed on the server's thread.
        void UpdateInfo();
        std::mutex _infoMutex;
        std::vector<std::string> _infoPlayers;
        // The session's rules, sent once to each player in the world (Shared::RPC::GameRules).
        void SendRules();
        std::vector<uint64_t> _rulesSent;
        float _timeHour = -1.0f; // /time: overrides server.json's time_hour
        bool _spawnSet  = false; // /setspawn: overrides server.json's spawn
        float _spawn[4] {};
    };
} // namespace AvatarMP
