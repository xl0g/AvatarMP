#include "rules_module.h"

#include "core/module_support.h"
#include "core/server.h"
#include "features/bot/bot_module.h"
#include "features/player/player_snapshot.h"
#include "features/security/security_module.h"

#include "shared/features/player/player_entity.h"
#include "shared/rpc/game_rules.h"
#include "shared/rpc/world_time.h"
#include "shared/rpc/world_weather.h"

#include <logging/logger.h>
#include <networking/network_server.h>
#include <networking/replication/replication_manager.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <optional>

namespace AvatarMP::Features::Rules {
    using Player::PlayerSnapshot;
    using Player::Snapshot;

    RulesModule::RulesModule(Server &server, Bot::BotModule &bot, Say say): _server(server), _bot(bot), _say(std::move(say)) {
        auto *net = _server.GetNetworkingEngine()->GetNetworkServer();
        if (!net) {
            return;
        }
        // The keeper's game reporting its time of day: the clock everyone follows.
        net->RegisterRPC<Shared::RPC::WorldTime>([this](const Shared::RPC::WorldTime &report, Framework::Networking::Sender sender, EntityWorld &) {
            const uint64_t from = sender.Avatar();
            if (!from || !(report.hour >= 0.0f && report.hour < 24.0f) || !_server.GetSecurity().Allow(sender.Guid(), Security::Budget::WorldTime)) {
                return;
            }
            _server.PostToTick([this, from, hour = report.hour]() {
                if (from == _keeper) {
                    _clockHour = hour;
                }
            });
        });
    }

    // Each player's time to follow: frozen at /time or server.json's time_hour (time_frozen); else the
    // keeper's running clock, or, before its first report, server.json's time_hour to start from.
    void RulesModule::SendWorldTime(const std::vector<std::pair<uint64_t, MafiaNet::PeerGuid>> &players, bool onlyNewcomers) {
        auto *net = _server.GetNetworkingEngine()->GetNetworkServer();
        if (!net) {
            return;
        }
        const auto config      = _server.GetModConfig();
        const float configured = static_cast<float>(config.Get<double>("time_hour"));
        const bool frozen      = _timeHour >= 0.0f || (config.Get<bool>("time_frozen") && configured >= 0.0f);
        const float hour       = _timeHour >= 0.0f ? _timeHour : (frozen || _clockHour < 0.0f ? configured : _clockHour);
        for (const auto &[id, owner] : players) {
            const bool fresh = std::find(_timeSent.begin(), _timeSent.end(), id) == _timeSent.end();
            if (onlyNewcomers && !fresh) {
                continue;
            }
            if (fresh) {
                _timeSent.push_back(id);
            }
            Shared::RPC::WorldTime time;
            time.hour   = hour >= 0.0f ? std::fmod(hour, 24.0f) : -1.0f;
            time.frozen = frozen ? 1 : 0;
            time.keeper = id == _keeper && !frozen ? 1 : 0;
            net->SendRPC(time, MafiaNet::ToGuid(owner));
        }
    }

    void RulesModule::Update() {
        const double now  = Seconds();
        auto *net         = _server.GetNetworkingEngine()->GetNetworkServer();
        auto *replication = Replication(_server);
        if (!net || !replication || now - _lastSent < 1.0) {
            return;
        }
        _lastSent = now;
        const auto config = _server.GetModConfig();
        Shared::RPC::GameRules rules;
        rules.pvp         = config.Get<bool>("pvp") ? 1 : 0;
        rules.shotScale   = static_cast<float>(config.Get<double>("pvp_shot_scale"));
        rules.arrowDamage = static_cast<float>(config.Get<double>("pvp_arrow_damage"));
        rules.hud         = config.Get<bool>("hud") ? 1 : 0;
        // Only a frozen time goes with the rules; a running one is the shared clock (WorldTime).
        rules.timeFrozen  = (_timeHour >= 0.0f || config.Get<bool>("time_frozen")) ? 1 : 0;
        rules.timeHour    = !rules.timeFrozen ? -1.0f : (_timeHour >= 0.0f ? _timeHour : static_cast<float>(config.Get<double>("time_hour")));
        rules.ambient     = config.Get<bool>("ambient_npcs") ? 1 : 0;
        rules.population  = PopulationMask();
        rules.pvpHostile  = PvpHostile();
        if (_spawnSet) {
            rules.hasSpawn = 1;
            std::copy(std::begin(_spawn), std::end(_spawn), std::begin(rules.spawn));
        }
        else if (const auto spawn = config.Get<nlohmann::json>("spawn"); spawn.is_array() && spawn.size() >= 3) {
            rules.hasSpawn = 1;
            for (size_t i = 0; i < 4 && i < spawn.size(); ++i) {
                rules.spawn[i] = spawn[i].is_number() ? spawn[i].get<float>() : 0.0f;
            }
        }
        for (const auto &item : config.Get<nlohmann::json>("loadout")) {
            if (item.is_string()) {
                rules.loadout += item.get<std::string>() + "\n";
            }
        }
        std::vector<uint64_t> present;
        std::vector<std::pair<uint64_t, MafiaNet::PeerGuid>> inWorld; // players in the world, by id
        struct Newcomer {
            MafiaNet::PeerGuid owner;
            std::string nickname;
            uint64_t id;
        };
        std::vector<Newcomer> newcomers;
        replication->GetWorld().ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
            const uint64_t id = player.Id();
            if (id == _bot.Id() || player->ownerGUID == MafiaNet::UNASSIGNED_PEER_GUID) {
                return;
            }
            present.push_back(id);
            if (player->position != glm::vec3(0.0f)) {
                inWorld.emplace_back(id, player->ownerGUID);
            }
            // Once in the world (a position sent).
            if (player->position != glm::vec3(0.0f) && std::find(_rulesSent.begin(), _rulesSent.end(), id) == _rulesSent.end()) {
                newcomers.push_back({player->ownerGUID, player->nickname, id});
                _rulesSent.push_back(id);
            }
        });
        // A /population change: everyone in the world gets the rules again (no new playerReady).
        if (_populationChanged || _rulesChanged) {
            _populationChanged = false;
            _rulesChanged      = false;
            for (const auto &[id, owner] : inWorld) {
                if (std::none_of(newcomers.begin(), newcomers.end(), [&](const Newcomer &n) { return n.id == id; })) {
                    net->SendRPC(rules, MafiaNet::ToGuid(owner));
                }
            }
        }
        for (const auto &newcomer : newcomers) {
            if (rules.hasSpawn) {
                _server.GetSecurity().GrantTeleport(newcomer.id, 15.0); // their game puts them at the spawn
            }
            net->SendRPC(rules, MafiaNet::ToGuid(newcomer.owner));
            _server.EmitPlayerEvent("playerReady", newcomer.id); // in the world: scripts can talk to it
            Framework::Logging::GetLogger("AvatarMP")->info("Rules sent to {} (pvp {}, shot scale {:.2f}, arrow {:.0f}, hostile {}, hud {})", newcomer.nickname, rules.pvp, rules.shotScale, rules.arrowDamage, rules.pvpHostile, rules.hud);
        }
        // The time keeper: the one there is, else the first player in the world.
        std::sort(inWorld.begin(), inWorld.end());
        if (std::none_of(inWorld.begin(), inWorld.end(), [&](const auto &p) { return p.first == _keeper; })) {
            const uint64_t previous = _keeper;
            _keeper                 = inWorld.empty() ? 0 : inWorld.front().first;
            if (_keeper != previous) {
                Framework::Logging::GetLogger("AvatarMP")->info("Time: kept by player {} (clock {:.2f} h)", _keeper, _clockHour);
                _timeSent.clear(); // everyone told who keeps it
            }
        }
        // A player entering the world gets the time at once; everyone every 5 s.
        SendWorldTime(inWorld, true);
        if (now - _timeSentAt >= 5.0) {
            _timeSentAt = now;
            SendWorldTime(inWorld, false);
        }
        _timeSent.erase(std::remove_if(_timeSent.begin(), _timeSent.end(), [&](uint64_t id) {
            return std::none_of(inWorld.begin(), inWorld.end(), [&](const auto &p) { return p.first == id; });
        }), _timeSent.end());
        // The weather: at once to a player entering the world, to everyone every 5 s (it is only
        // applied where it differs, docs/re/world.md 1c).
        {
            const int state      = WeatherState();
            const bool everyone  = now - _weatherSentAt >= 5.0;
            if (everyone) {
                _weatherSentAt = now;
            }
            for (const auto &[id, owner] : inWorld) {
                const bool fresh = std::find(_weatherSent.begin(), _weatherSent.end(), id) == _weatherSent.end();
                if (!fresh && !everyone) {
                    continue;
                }
                Shared::RPC::WorldWeather weather;
                weather.state     = static_cast<uint8_t>(state);
                weather.immediate = fresh || !_weatherSmooth ? 1 : 0;
                net->SendRPC(weather, MafiaNet::ToGuid(owner));
                if (fresh) {
                    _weatherSent.push_back(id);
                }
            }
            _weatherSent.erase(std::remove_if(_weatherSent.begin(), _weatherSent.end(), [&](uint64_t id) {
                return std::none_of(inWorld.begin(), inWorld.end(), [&](const auto &p) { return p.first == id; });
            }), _weatherSent.end());
        }
        // Players gone: forgotten.
        _rulesSent.erase(std::remove_if(_rulesSent.begin(), _rulesSent.end(), [&](uint64_t id) {
            return std::find(present.begin(), present.end(), id) == present.end();
        }), _rulesSent.end());
    }

    // /setspawn: where players are put on entering the world, here (until the server restarts;
    // server.json "spawn" keeps one); /setspawn off: where their game puts them.
    void RulesModule::HandleSetSpawn(uint64_t senderNetworkId, const std::vector<std::string> &args) {
        if (!args.empty() && args[0] == "off") {
            _spawnSet = false;
            _say("Spawn point removed.");
            return;
        }
        std::optional<PlayerSnapshot> sender;
        if (auto *replication = Replication(_server)) {
            if (const auto player = replication->GetWorld().Read<Shared::Entities::PlayerEntity>(senderNetworkId)) {
                sender = Snapshot(*player);
            }
        }
        if (sender) {
            const glm::quat &q = sender->rotation;
            _spawn[0]          = sender->position.x;
            _spawn[1]          = sender->position.y;
            _spawn[2]          = sender->position.z;
            _spawn[3]          = std::atan2(2.0f * (q.w * q.y + q.x * q.z), 1.0f - 2.0f * (q.x * q.x + q.y * q.y));
            _spawnSet          = true;
            _say(fmt::format("Spawn point set at {:.0f} {:.0f} {:.0f}: players entering the world come here.", _spawn[0], _spawn[1], _spawn[2]));
            Framework::Logging::GetLogger("AvatarMP")->info("Spawn point: [{:.2f}, {:.2f}, {:.2f}, {:.3f}] (put it in server.json \"spawn\" to keep it)", _spawn[0], _spawn[1], _spawn[2], _spawn[3]);
        }
    }

    // /time <hour>: the world's time for everyone, held there; /time off: each game its own.
    void RulesModule::HandleTime(const std::vector<std::string> &args) {
        if (!args.empty() && args[0] != "off") {
            _timeHour = std::clamp(static_cast<float>(std::atof(args[0].c_str())), 0.0f, 23.99f);
            _say(fmt::format("Time set to {:.1f} h for everyone.", _timeHour));
        }
        else {
            _timeHour = -1.0f;
            _say("Time left to each game.");
        }
        _rulesSent.clear(); // sent again to everyone
        _timeSent.clear();
    }
    namespace {
        // The game's weather states by name (docs/re/world.md 1c), 0: free.
        int WeatherByName(const std::string &name) {
            static const char *const kNames[] = {"free", "good", "overcast", "clearing", "rain", "storm"};
            for (int i = 0; i < 6; ++i) {
                if (name == kNames[i]) {
                    return i;
                }
            }
            const int n = std::atoi(name.c_str());
            return n >= 1 && n <= 5 ? n : -1;
        }
    } // namespace

    int RulesModule::WeatherState() {
        if (_weather >= 0) {
            return _weather;
        }
        const int configured = WeatherByName(_server.GetModConfig().Get<std::string>("weather"));
        return configured >= 0 ? configured : 0;
    }

    uint8_t RulesModule::PopulationMask() {
        if (_population >= 0) {
            return static_cast<uint8_t>(_population);
        }
        const auto config = _server.GetModConfig();
        if (config.Get<std::string>("world_population") == "server") {
            return 0;
        }
        uint8_t mask = 0;
        for (const auto &item : config.Get<nlohmann::json>("native_population")) {
            for (const auto &kind : Shared::RPC::Population::kKinds) {
                if (item.is_string() && item.get<std::string>() == kind.name) {
                    mask |= kind.bit;
                }
            }
        }
        return mask;
    }

    void RulesModule::HandlePopulation(const std::vector<std::string> &args) {
        using namespace Shared::RPC::Population;
        auto list = [](uint8_t mask) {
            std::string out;
            for (const auto &kind : kKinds) {
                out += fmt::format("{}{} {}", out.empty() ? "" : ", ", kind.name, (mask & kind.bit) ? "on" : "off");
            }
            return out;
        };
        uint8_t mask = PopulationMask();
        if (args.empty()) {
            _say(fmt::format("Population: {}. Usage: /population all|none|config|<kind> [on|off]", list(mask)));
            return;
        }
        if (args[0] == "config") {
            _population = -1;
        }
        else if (args[0] == "all" || args[0] == "none") {
            _population = args[0] == "all" ? kAll : 0;
        }
        else {
            const auto kind = std::find_if(std::begin(kKinds), std::end(kKinds), [&](const Kind &k) { return args[0] == k.name; });
            if (kind == std::end(kKinds)) {
                _say("Usage: /population all|none|config|<kind> [on|off]; kinds: wildlife, navi, resistance, rda, other, decor, ambient");
                return;
            }
            const bool on = args.size() < 2 ? !(mask & kind->bit) : args[1] == "on";
            _population   = on ? (mask | kind->bit) : (mask & ~kind->bit);
        }
        _populationChanged = true;
        _lastSent          = 0.0;
        _say(fmt::format("Population: {} (new spawns; what is already there stays).", list(PopulationMask())));
    }

    uint8_t RulesModule::PvpHostile() {
        using Rules = Shared::RPC::GameRules;
        if (_pvpHostile >= 0) {
            return static_cast<uint8_t>(_pvpHostile);
        }
        // "teams" is reserved (GameRules::kHostileTeams): no team ids yet, so not accepted.
        return _server.GetModConfig().Get<std::string>("pvp_hostile") == "always" ? Rules::kHostileAlways : Rules::kHostileNever;
    }

    void RulesModule::SetPvpHostile(int mode) {
        using Rules = Shared::RPC::GameRules;
        _pvpHostile   = mode < 0 ? -1 : (mode == Rules::kHostileAlways ? Rules::kHostileAlways : Rules::kHostileNever);
        _rulesChanged = true;
        _lastSent     = 0.0;
        const uint8_t now = PvpHostile();
        if (now == Rules::kHostileAlways && !_server.GetModConfig().Get<bool>("pvp")) {
            Framework::Logging::GetLogger("AvatarMP")->warn("pvp_hostile always with pvp off: players' reticles stay friendly (enemies only with pvp)");
        }
        Framework::Logging::GetLogger("AvatarMP")->info("pvp_hostile: {}", now == Rules::kHostileAlways ? "always" : "never");
    }

    void RulesModule::HandleWeather(const std::vector<std::string> &args) {
        const int state = args.empty() ? -1 : WeatherByName(args[0]);
        if (state < 0) {
            _say("Usage: /weather good|overcast|clearing|rain|storm|free");
            return;
        }
        _weather       = state;
        _weatherSmooth = true;
        _weatherSentAt = 0.0; // sent to everyone on the next update
        _say(state ? fmt::format("Weather set to {} for everyone.", args[0]) : std::string("Weather left to each game."));
    }
} // namespace AvatarMP::Features::Rules
