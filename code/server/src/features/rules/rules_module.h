#pragma once

#include "core/module_support.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <mafianet/types.h>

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
        // /weather good|overcast|clearing|rain|storm|free.
        void HandleWeather(const std::vector<std::string> &args);
        // /population [all|none|config|<kind> [on|off]]: the kinds of the game's own population.
        void HandlePopulation(const std::vector<std::string> &args);
        // Other players' characters to each player's reticle (GameRules::pvpHostile): overrides
        // server.json "pvp_hostile" and sends the rules again to everyone in the world. -1: server.json's.
        void SetPvpHostile(int mode);
        uint8_t PvpHostile();

      private:
        Server &_server;
        Bot::BotModule &_bot;
        Say _say;

        double _lastSent = 0.0; // the rules are looked at once a second
        std::vector<uint64_t> _rulesSent;
        float _timeHour = -1.0f; // /time: overrides server.json's time_hour
        // The shared running clock (Shared::RPC::WorldTime): the keeper's last reported hour.
        void SendWorldTime(const std::vector<std::pair<uint64_t, MafiaNet::PeerGuid>> &players, bool onlyNewcomers);
        uint64_t _keeper   = 0;     // the player whose game keeps the time
        float _clockHour   = -1.0f; // its last report; negative: none yet
        double _timeSentAt = 0.0;
        std::vector<uint64_t> _timeSent; // players sent the time since they entered the world
        // The world's weather (Shared::RPC::WorldWeather): /weather, else server.json "weather".
        int _weather = -1; // -1: server.json's; 0: free; 1..5 a state
        int WeatherState();
        std::vector<uint64_t> _weatherSent;
        double _weatherSentAt = 0.0;
        bool _weatherSmooth   = false; // a /weather change blends, a newcomer's is immediate
        int _population         = -1; // /population: overrides server.json's (-1: server.json's)
        bool _populationChanged = false;
        int _pvpHostile         = -1; // SetPvpHostile: overrides server.json's (-1: server.json's)
        bool _rulesChanged      = false; // the rules sent again to everyone in the world
        uint8_t PopulationMask();
        bool _spawnSet  = false; // /setspawn: overrides server.json's spawn
        float _spawn[4] {};
    };
} // namespace AvatarMP::Features::Rules
