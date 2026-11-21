#pragma once

#include <integrations/server/instance.h>
#include <networking/replication/world.h>

#include "shared/features/player/player_entity.h"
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

      private:
        // The bot, the test commands and the chat commands keep their state on the tick thread. What
        // the packet thread (RPC handlers, the On* overrides above) has for them is queued here and
        // run at the start of the next PostUpdate.
        void PostToTick(std::function<void()> task);
        void RunTickTasks();
        std::mutex _tickTasksMutex;
        std::vector<std::function<void()>> _tickTasks;
        // A chat command (or a test "bot" line), on the tick thread.
        void HandleCommand(uint64_t senderNetworkId, const std::string &command, const std::vector<std::string> &args);

        // Test stand-in for a second player, so remote players can be tried with one game running:
        // a server-owned avatar that replays the first player's own movement. None until asked
        // for: /bot follow replays it 3 s late; /bot record ... /bot stop records a path, which
        // /bot play then replays there and back again, the same every time; /bot off removes it.
        enum class BotMode {
            Follow,
            Play,
            Stand, // /bot stand: stays where the player stood, still
            Off,
        };
        void UpdateBot();
        void Say(const std::string &text);
        // Written on the tick thread; read by the damage handler on the packet thread.
        std::atomic<uint64_t> _botId {0};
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
            // The player's animation variables at that time (an AnimationState, all of them).
            std::shared_ptr<const std::string> animation;
            // Their mount then: state, and its animation variables.
            Shared::Entities::PlayerMount mount;
            std::shared_ptr<const std::string> mountAnimation;
        };
        // The animation variables of the player the bot copies (part 0: their character, 1: their
        // mount), as rebuilt from their messages.
        void OnAnimationState(uint64_t senderId, uint8_t part, const std::string &data);
        std::map<uint16_t, std::string> _anchorAnimation[2];
        int32_t _anchorStance = 0;
        uint64_t _anchorId    = 0;
        std::shared_ptr<const std::string> _anchorAnimationAll[2];
        const std::string *_botAnimationSent[2] {};
        // /bot look: -1 the anchor's look, else this gender (1 male) and face.
        int _botLook = -1;
        // /bot twin: a second bot beside the first, mirroring it (two characters changing at once).
        bool _botTwin     = false;
        uint64_t _twinId  = 0;
        // Test control from this machine only (POST /avatarmp/test): commands run on the next update.
        //   "bot <args>" as /bot; "items <32 hex> ..." the bot wears these items (its look, else the
        //   player's); "items" alone back to the player's.
        std::mutex _testMutex;
        std::vector<std::string> _testCommands;
        std::vector<std::array<uint8_t, 16>> _botItems;
        bool _botItemsOn = false;
        void RunTestCommands();
        // The followed player's shots, replayed by the bot 3 s later.
        std::deque<std::pair<double, std::string>> _botShots;
        std::deque<std::pair<double, std::string>> _botArrows;
        float _botHealth  = -1.0f;
        double _botDiedAt = 0.0;
        // Players' looks, by nickname, kept while the server runs (packet thread: SetLook, connects).
        std::mutex _looksMutex;
        std::map<std::string, Shared::Entities::PlayerLook> _looks;
        float _botFace[18] {};
        std::deque<TrailPose> _botTrail;
        bool _standRequested = false;
        TrailPose _standPose {};
        std::vector<TrailPose> _recording; // times from 0
        bool _recordingNow         = false;
        double _recordingStartedAt = 0.0;
        double _playStartedAt      = 0.0;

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
