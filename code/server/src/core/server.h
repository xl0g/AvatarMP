#pragma once

#include <chrono>

#include <integrations/server/instance.h>
#include <networking/replication/world.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace AvatarMP::Features {
    namespace Api {
        class ApiModule;
    }
    namespace Bot {
        class BotModule;
    }
    namespace Combat {
        class CombatModule;
    }
    namespace Commands {
        class CommandsModule;
    }
    namespace Player {
        class PlayerModule;
        class PresentationRelay;
    }
    namespace Recording {
        class RecordingService;
    }
    namespace Rules {
        class RulesModule;
    }
    namespace Security {
        class SecurityModule;
    }
    namespace World {
        class WorldModule;
    }
    namespace Voice {
        class VoiceModule;
    }
} // namespace AvatarMP::Features

namespace AvatarMP {
    using EntityWorld = Framework::Networking::Replication::World;

    // Composition only: the server owns the feature modules, builds them in PostInit, runs their
    // tick in PostUpdate and forwards the Framework's callbacks to the module that owns them
    // (docs/design/server_architecture.md).
    class Server final: public Framework::Integrations::Server::Instance {
      public:
        Server();
        ~Server() override;

        void PostInit() override;
        void PreShutdown() override;
        void PostUpdate() override;

        // Called on the packet thread (Framework 41+, docs/migrating_to_the_packet_thread.md).
        void OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &info, EntityWorld &world) override;
        void OnPlayerDisconnect(MafiaNet::PeerGuid guid, EntityWorld &world) override;
        void OnChatMessage(uint64_t senderNetworkId, const std::string &text, EntityWorld &world) override;
        void OnChatCommand(uint64_t senderNetworkId, const std::string &text, const std::string &command, const std::vector<std::string> &args, EntityWorld &world) override;
        // A server console line no built-in command claimed: a chat command with every right.
        void OnConsoleCommand(const std::string &text, const std::string &command, const std::vector<std::string> &args) override;
        // A player started or stopped talking (features/voice); the tick thread.
        void OnPlayerVoiceStateChanged(uint64_t networkId, bool talking) override;

        // Permissions, message budgets and the server's grants (features/security). Built first in
        // PostInit; any thread.
        Features::Security::SecurityModule &GetSecurity() {
            return *_security;
        }

        // A player's animation messages to the connections that stream that player (features/player);
        // any thread outside a world handle's scope.
        Features::Player::PresentationRelay &GetPresentationRelay() {
            return *_relay;
        }

        // The bot, the test commands and the chat commands keep their state on the tick thread. What
        // the packet thread (RPC handlers, the On* overrides above) has for them is queued here and
        // run at the start of the next PostUpdate.
        void PostToTick(std::function<void()> task);

        // To the resources' scripts (Events.on), with the player's Player object: "playerConnect" (an
        // avatar was made for a connection), "playerReady" (in the world), "playerDisconnect". Any
        // thread: run on the script thread.
        void EmitPlayerEvent(const char *eventName, uint64_t playerId);
        // The same with a number (World's npc ids: core/script_world.h).
        void EmitScriptEvent(const char *eventName, double value);
        // The mod's script globals (World) in every runtime.
        void ModuleRegister(Framework::Scripting::Engine *engine) override;

      private:
        void WatchResourceFiles();
        std::chrono::steady_clock::time_point _lastFileWatch {};
        bool _fileWatchOn = false; // script thread

        void RunTickTasks();
        std::mutex _tickTasksMutex;
        std::vector<std::function<void()>> _tickTasks;

        std::unique_ptr<Features::Security::SecurityModule> _security;
        std::unique_ptr<Features::Player::PresentationRelay> _relay;
        std::unique_ptr<Features::Bot::BotModule> _bot;
        std::unique_ptr<Features::Rules::RulesModule> _rules;
        std::unique_ptr<Features::World::WorldModule> _world;
        std::unique_ptr<Features::Player::PlayerModule> _player;
        std::unique_ptr<Features::Combat::CombatModule> _combat;
        std::unique_ptr<Features::Api::ApiModule> _api;
        std::unique_ptr<Features::Commands::CommandsModule> _commands;
        std::unique_ptr<Features::Voice::VoiceModule> _voice;
        // Every real player's session on disk, and replays of them (rec ...). Declared last so it is
        // destroyed first, while _commands, which its Say callback reaches, is still there. The
        // modules holding a reference to it do not use it on the way out.
        std::unique_ptr<Features::Recording::RecordingService> _recordingService;
    };
} // namespace AvatarMP
