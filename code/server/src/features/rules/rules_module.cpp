#include "rules_module.h"

#include "core/server.h"
#include "features/bot/bot_module.h"
#include "features/player/player_snapshot.h"

#include "shared/features/player/player_entity.h"
#include "shared/rpc/game_rules.h"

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

    RulesModule::RulesModule(Server &server, Bot::BotModule &bot, Say say): _server(server), _bot(bot), _say(std::move(say)) {}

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
        rules.timeHour    = _timeHour >= 0.0f ? _timeHour : static_cast<float>(config.Get<double>("time_hour"));
        rules.timeFrozen  = (_timeHour >= 0.0f || config.Get<bool>("time_frozen")) ? 1 : 0;
        rules.ambient     = config.Get<bool>("ambient_npcs") ? 1 : 0;
        rules.serverPopulation = config.Get<std::string>("world_population") == "server" ? 1 : 0;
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
        struct Newcomer {
            MafiaNet::PeerGuid owner;
            std::string nickname;
        };
        std::vector<Newcomer> newcomers;
        replication->GetWorld().ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
            const uint64_t id = player.Id();
            if (id == _bot.Id() || player->ownerGUID == MafiaNet::UNASSIGNED_PEER_GUID) {
                return;
            }
            present.push_back(id);
            // Once in the world (a position sent).
            if (player->position != glm::vec3(0.0f) && std::find(_rulesSent.begin(), _rulesSent.end(), id) == _rulesSent.end()) {
                newcomers.push_back({player->ownerGUID, player->nickname});
                _rulesSent.push_back(id);
            }
        });
        for (const auto &newcomer : newcomers) {
            net->SendRPC(rules, MafiaNet::ToGuid(newcomer.owner));
            Framework::Logging::GetLogger("AvatarMP")->info("Rules sent to {} (pvp {}, shot scale {:.2f}, arrow {:.0f}, hud {})", newcomer.nickname, rules.pvp, rules.shotScale, rules.arrowDamage, rules.hud);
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
    }
} // namespace AvatarMP::Features::Rules
