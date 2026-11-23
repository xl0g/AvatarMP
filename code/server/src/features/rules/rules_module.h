#pragma once

#include "core/module_support.h"

#include <cstdint>
#include <string>
#include <vector>

namespace AvatarMP {
    class Server;
}

namespace AvatarMP::Features::Bot {
    class BotModule;
}

namespace AvatarMP::Features::Rules {
    // The session's rules (server.json "mod", overridden by /time and /setspawn), sent once to each
    // player in the world (Shared::RPC::GameRules), and again to everyone when they change.
    //
    // Threads: the tick thread only.
    class RulesModule final {
      public:
        RulesModule(Server &server, Bot::BotModule &bot, Say say);

        RulesModule(const RulesModule &)            = delete;
        RulesModule &operator=(const RulesModule &) = delete;

        void Update();

        // /setspawn [off], from the player `senderId`.
        void HandleSetSpawn(uint64_t senderId, const std::vector<std::string> &args);
        // /time <hour>|off.
        void HandleTime(const std::vector<std::string> &args);

      private:
        Server &_server;
        Bot::BotModule &_bot;
        Say _say;

        double _lastSent = 0.0; // the rules are looked at once a second
        std::vector<uint64_t> _rulesSent;
        float _timeHour = -1.0f; // /time: overrides server.json's time_hour
        bool _spawnSet  = false; // /setspawn: overrides server.json's spawn
        float _spawn[4] {};
    };
} // namespace AvatarMP::Features::Rules
