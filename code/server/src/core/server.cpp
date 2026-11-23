#include "server.h"

#include "core/module_support.h"
#include "features/player/player_snapshot.h"
#include "shared/features/player/player_entity.h"
#include "shared/rpc/animation_state.h"
#include "shared/rpc/set_look.h"
#include "shared/rpc/shots.h"
#include "shared/rpc/arrows.h"
#include "shared/rpc/damage.h"
#include "shared/rpc/game_rules.h"
#include "shared/rpc/player_action.h"

#include <core_modules.h>
#include <http/webserver.h>
#include <httplib.h>
#include <nlohmann/json.hpp>
#include <logging/logger.h>
#include <networking/network_server.h>
#include <networking/rpc/chat_message.h>
#include <networking/replication/replication_manager.h>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <optional>
#include <cctype>
#include <chrono>
#include <iterator>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <array>
#include <sstream>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace AvatarMP {
    using Features::Player::PlayerSnapshot;
    using Features::Player::Snapshot;

    void Server::PostInit() {
        _recordingService = std::make_unique<Features::Recording::RecordingService>(*this, [this](const std::string &text) {
            Say(text);
        });
        _bot = std::make_unique<Features::Bot::BotModule>(*this, [this](const std::string &text) {
            Say(text);
        });
        // Players stream within PlayerEntity::kStreamRange of each other (set on every avatar and bot
        // below), with a margin before they stream out again.
        if (auto *replication = Replication(*this)) {
            replication->SetInterestStreamOutMargin(Shared::Entities::PlayerEntity::kStreamOutMargin);
            Framework::Logging::GetLogger("AvatarMP")->info("Players stream within {:.0f} m (out past {:.0f} m)", Shared::Entities::PlayerEntity::kStreamRange,
                Shared::Entities::PlayerEntity::kStreamRange + Shared::Entities::PlayerEntity::kStreamOutMargin);
        }
        else {
            Framework::Logging::GetLogger("AvatarMP")->warn("No replication manager at PostInit: the stream-out margin is not set");
        }
        // The launcher's server list asks each server who is on (GET /avatarmp).
        if (auto *web = GetWebserver()) {
            const int maxPlayers = GetOptions().maxPlayers;
            web->RegisterRequest("/avatarmp", [this, maxPlayers](const httplib::Request &, httplib::Response &res) {
                nlohmann::json root;
                {
                    std::lock_guard lock(_infoMutex);
                    root["players"] = _infoPlayers.size();
                    root["names"]   = _infoPlayers;
                }
                root["max_players"] = maxPlayers;
                res.set_header("Access-Control-Allow-Origin", "*");
                res.set_content(root.dump(), "application/json");
                res.status = 200;
            });
            // Tests run from this machine (scripts, never players): bot commands and bot items.
            web->RegisterPostRequest("/avatarmp/test", [this](const httplib::Request &req, httplib::Response &res, const httplib::ContentReader &reader) {
                std::string body;
                reader([&body](const char *data, size_t length) {
                    if (body.size() < 64 * 1024) {
                        body.append(data, length);
                    }
                    return true;
                });
                if (req.remote_addr != "127.0.0.1" && req.remote_addr != "::1") {
                    res.status = 403;
                    return;
                }
                std::istringstream lines(body);
                std::lock_guard lock(_testMutex);
                for (std::string line; std::getline(lines, line);) {
                    if (!line.empty()) {
                        _testCommands.push_back(line);
                    }
                }
                res.set_content("ok", "text/plain");
                res.status = 200;
            });
            // The launcher sends the mod's trace of each session when the game closes (crash or
            // not): kept in reports/ beside the server, the newest 200, each cut to 2 MB.
            web->RegisterPostRequest("/avatarmp/report", [](const httplib::Request &req, httplib::Response &res, const httplib::ContentReader &reader) {
                constexpr size_t kMaxReport = 2u << 20;
                std::string body;
                reader([&body](const char *data, size_t length) {
                    if (body.size() < kMaxReport) {
                        body.append(data, std::min(length, kMaxReport - body.size()));
                    }
                    return true;
                });
                std::string name = req.has_param("name") ? req.get_param_value("name") : "player";
                name.erase(std::remove_if(name.begin(), name.end(), [](unsigned char c) {
                    return !std::isalnum(c) && c != '-' && c != '_';
                }), name.end());
                if (name.empty()) {
                    name = "player";
                }
                name.resize(std::min<size_t>(name.size(), 24));
                const std::string kind = req.has_param("crash") && req.get_param_value("crash") == "1" ? "crash" : "session";

                static std::mutex mutex;
                std::lock_guard lock(mutex);
                std::error_code error;
                const std::filesystem::path folder = "reports";
                std::filesystem::create_directories(folder, error);
                const std::time_t now = std::time(nullptr);
                std::tm local {};
#ifdef _WIN32
                localtime_s(&local, &now);
#else
                localtime_r(&now, &local);
#endif
                char stamp[32];
                std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
                const auto file = folder / (std::string(stamp) + "_" + kind + "_" + name + ".log");
                std::ofstream(file, std::ios::binary) << body;
                Framework::Logging::GetLogger("AvatarMP")->info("{} report from {} ({} bytes): {}", kind, name, body.size(), file.string());

                std::vector<std::filesystem::path> reports;
                for (const auto &entry : std::filesystem::directory_iterator(folder, error)) {
                    reports.push_back(entry.path());
                }
                if (reports.size() > 200) {
                    std::sort(reports.begin(), reports.end());
                    for (size_t i = 0; i + 200 < reports.size(); ++i) {
                        std::filesystem::remove(reports[i], error);
                    }
                }
                res.set_content("ok", "text/plain");
                res.status = 200;
            });
        }
        // Each player's animation variables go to everyone else, as they are (lossy and in order:
        // a newer one replaces a lost one, and all of them come twice a second).
        // The handlers run on the packet thread: they relay at once, and hand what the bot needs to
        // the tick thread (PostToTick).
        using Framework::Networking::Sender;
        if (auto *net = GetNetworkingEngine()->GetNetworkServer()) {
            net->RegisterRPC<Shared::RPC::AnimationState>([this, net](const Shared::RPC::AnimationState &payload, Sender sender, EntityWorld &) {
                const uint64_t senderId = sender.Avatar();
                if (!senderId || payload.data.empty()) {
                    return;
                }
                Shared::RPC::AnimationState relayed;
                relayed.playerId = senderId;
                relayed.part     = payload.part > 3 ? 0 : payload.part; // 2: movement block, 3: extra state blocks
                relayed.data     = payload.data;
                net->BroadcastRPC(relayed, MafiaNet::Priority::High, MafiaNet::Reliability::UnreliableSequenced, sender.Connection(), Framework::Networking::Channel::Presentation);
                _recordingService->NotifyAnimationState(senderId, relayed.part, relayed.data);
                PostToTick([this, senderId, part = relayed.part, data = payload.data]() {
                    _bot->OnAnimationState(senderId, part, data);
                });
            });
            // A player's gun shots go to everyone else; the bot keeps the ones it replays.
            net->RegisterRPC<Shared::RPC::Shots>([this, net](const Shared::RPC::Shots &payload, Sender sender, EntityWorld &) {
                const uint64_t senderId = sender.Avatar();
                if (!senderId || payload.entries.empty()) {
                    return;
                }
                Shared::RPC::Shots relayed;
                relayed.playerId = senderId;
                relayed.entries  = payload.entries;
                net->BroadcastRPC(relayed, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, sender.Connection(), Framework::Networking::Channel::Presentation);
                _recordingService->NotifyShots(senderId, relayed.entries);
                PostToTick([this, senderId, at = Seconds(), entries = payload.entries]() {
                    _bot->OnShots(senderId, at, entries);
                });
            });
            // PvP: damage the shooter's game saw on its character of the victim goes to the victim's
            // game. The bot keeps a health of its own (test).
            net->RegisterRPC<Shared::RPC::Damage>([this, net](const Shared::RPC::Damage &payload, Sender sender, EntityWorld &world) {
                const uint64_t senderId = sender.Avatar();
                if (!senderId || payload.amount <= 0.0f || payload.amount > 10000.0f) {
                    return;
                }
                // A replay has no game to be hurt in.
                if (_recordingService->IsReplay(payload.targetId)) {
                    return;
                }
                std::string senderName, targetName;
                MafiaNet::PeerGuid targetOwner = MafiaNet::UNASSIGNED_PEER_GUID;
                if (payload.targetId == senderId) {
                    const auto player = world.Read<Shared::Entities::PlayerEntity>(senderId);
                    if (!player) {
                        return;
                    }
                    senderName = targetName = player->nickname;
                    targetOwner             = player->ownerGUID;
                }
                else {
                    const auto [from, target] = world.Read<Shared::Entities::PlayerEntity, Shared::Entities::PlayerEntity>(senderId, payload.targetId);
                    if (!from || !target) {
                        return;
                    }
                    senderName  = from->nickname;
                    targetName  = target->nickname;
                    targetOwner = target->ownerGUID;
                }
                if (payload.targetId == _bot->Id()) {
                    PostToTick([this, targetId = payload.targetId, amount = payload.amount]() {
                        _bot->OnDamage(targetId, amount);
                    });
                    return;
                }
                Shared::RPC::Damage forwarded;
                forwarded.targetId = payload.targetId;
                forwarded.sourceId = senderId;
                forwarded.amount   = payload.amount;
                net->SendRPC(forwarded, MafiaNet::ToGuid(targetOwner));
                Framework::Logging::GetLogger("AvatarMP")->info("{} hit {} for {:.0f}", senderName, targetName, payload.amount);
            });
            // Arrows likewise.
            net->RegisterRPC<Shared::RPC::Arrows>([this, net](const Shared::RPC::Arrows &payload, Sender sender, EntityWorld &) {
                const uint64_t senderId = sender.Avatar();
                if (!senderId || payload.entries.empty()) {
                    return;
                }
                Shared::RPC::Arrows relayed;
                relayed.playerId = senderId;
                relayed.entries  = payload.entries;
                net->BroadcastRPC(relayed, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, sender.Connection(), Framework::Networking::Channel::Presentation);
                _recordingService->NotifyArrows(senderId, relayed.entries);
                PostToTick([this, senderId, at = Seconds(), entries = payload.entries]() {
                    _bot->OnArrows(senderId, at, entries);
                });
            });
            // A player's look from the appearance editor: kept, and sent to everyone.
            net->RegisterRPC<Shared::RPC::SetLook>([this](const Shared::RPC::SetLook &payload, Sender sender, EntityWorld &world) {
                auto player = world.Write<Shared::Entities::PlayerEntity>(sender.Avatar());
                if (!player) {
                    return;
                }
                player->look       = payload.look;
                player->look.known = 1;
                {
                    std::lock_guard lock(_looksMutex);
                    _looks[player->nickname] = player->look;
                }
                player->ForceState();
                Framework::Logging::GetLogger("AvatarMP")->info("{} changed their look ({}, {} items)", player->nickname, player->look.isMale ? "male" : "female", player->look.itemCount);
            });
        }

        Framework::Logging::GetLogger("AvatarMP")->info("Server ready");
    }

    void Server::PreShutdown() {
        if (_recordingService) {
            _recordingService->Reset();
        }
        Framework::Logging::GetLogger("AvatarMP")->info("Server shutting down");
    }

    void Server::PostToTick(std::function<void()> task) {
        std::lock_guard lock(_tickTasksMutex);
        _tickTasks.push_back(std::move(task));
    }

    void Server::RunTickTasks() {
        std::vector<std::function<void()>> tasks;
        {
            std::lock_guard lock(_tickTasksMutex);
            tasks.swap(_tickTasks);
        }
        for (auto &task : tasks) {
            task();
        }
    }

    void Server::PostUpdate() {
        RunTickTasks();
        RunTestCommands();
        _bot->Update();
        _recordingService->Update();
        LogPlayerPositions();
        UpdateInfo();
        SendRules();
    }

    void Server::RunTestCommands() {
        std::vector<std::string> commands;
        {
            std::lock_guard lock(_testMutex);
            commands.swap(_testCommands);
        }
        for (const auto &line : commands) {
            std::istringstream in(line);
            std::string word;
            in >> word;
            std::vector<std::string> args;
            for (std::string arg; in >> arg;) {
                args.push_back(arg);
            }
            if (word == "bot" || word == "rec") {
                HandleCommand(_bot->AnchorId(), word, args);
            }
            else if (word == "items") {
                _bot->SetItems(args);
            }
            // tp <x> <y> <z> [heading]: the anchor player teleported there by their game (a recording
            // replayed where it was made, on its own terrain, rather than moved beside them).
            else if (word == "tp" && args.size() >= 3) {
                auto *net         = GetNetworkingEngine()->GetNetworkServer();
                auto *replication = Replication(*this);
                if (!net || !replication) {
                    continue;
                }
                std::optional<PlayerSnapshot> anchor;
                if (const auto player = replication->GetWorld().Read<Shared::Entities::PlayerEntity>(_bot->AnchorId())) {
                    anchor = Snapshot(*player);
                }
                if (!anchor) {
                    Framework::Logging::GetLogger("AvatarMP")->warn("test: tp: no anchor player");
                    continue;
                }
                Shared::RPC::PlayerAction action;
                action.kind = Shared::RPC::PlayerAction::Teleport;
                for (size_t i = 0; i < 3; ++i) {
                    action.position[i] = static_cast<float>(std::atof(args[i].c_str()));
                }
                action.heading = args.size() > 3 ? static_cast<float>(std::atof(args[3].c_str())) : 0.0f;
                net->SendRPC(action, MafiaNet::ToGuid(anchor->owner));
            }
            Framework::Logging::GetLogger("AvatarMP")->info("test: {}", line);
        }
    }

    void Server::Say(const std::string &text) {
        if (auto *net = GetNetworkingEngine()->GetNetworkServer()) {
            Framework::Networking::RPC::ChatMessage message;
            message.author = "Server";
            message.text   = text;
            net->BroadcastRPC(message);
        }
        Framework::Logging::GetLogger("Chat")->info("Server: {}", text);
    }

    void Server::OnChatCommand(uint64_t senderNetworkId, const std::string &, const std::string &command, const std::vector<std::string> &args, EntityWorld &) {
        // The commands work on the bot's and the session's state, which the tick thread keeps.
        PostToTick([this, senderNetworkId, command, args]() {
            HandleCommand(senderNetworkId, command, args);
        });
    }

    void Server::HandleCommand(uint64_t senderNetworkId, const std::string &command, const std::vector<std::string> &args) {
        // /tp <name>, /heal [name], /revive <name>: done to a player's own character by their game.
        if (command == "tp" || command == "heal" || command == "revive") {
            auto *net         = GetNetworkingEngine()->GetNetworkServer();
            auto *replication = Replication(*this);
            if (!net || !replication) {
                return;
            }
            const auto lower = [](std::string text) {
                std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
                return text;
            };
            std::optional<PlayerSnapshot> sender, named;
            const std::string wanted = args.empty() ? "" : lower(args[0]);
            replication->GetWorld().ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
                if (player.Id() == senderNetworkId) {
                    sender = Snapshot(*player);
                }
                // A name, or its start.
                if (!wanted.empty() && !named && lower(player->nickname).rfind(wanted, 0) == 0) {
                    named = Snapshot(*player);
                }
            });
            if (!sender) {
                return;
            }
            if (!wanted.empty() && !named) {
                Say(fmt::format("No player named {}.", args[0]));
                return;
            }
            const auto headingOf = [](const glm::quat &q) {
                return std::atan2(2.0f * (q.w * q.y + q.x * q.z), 1.0f - 2.0f * (q.x * q.x + q.y * q.y));
            };
            Shared::RPC::PlayerAction action;
            const PlayerSnapshot *target = nullptr;
            if (command == "tp") {
                if (!named || named->id == sender->id) {
                    Say("/tp <name>: to that player.");
                    return;
                }
                target      = &*sender;
                action.kind = Shared::RPC::PlayerAction::Teleport;
                // A step behind them.
                const float heading = headingOf(named->rotation);
                action.position[0]  = named->position.x - 2.0f * std::sin(heading);
                action.position[1]  = named->position.y;
                action.position[2]  = named->position.z - 2.0f * std::cos(heading);
                action.heading      = heading;
                Say(fmt::format("{} goes to {}.", sender->nickname, named->nickname));
            }
            else {
                target      = named ? &*named : &*sender;
                action.kind = command == "heal" ? Shared::RPC::PlayerAction::Heal : Shared::RPC::PlayerAction::Revive;
                action.position[0] = target->position.x;
                action.position[1] = target->position.y;
                action.position[2] = target->position.z;
                action.heading     = headingOf(target->rotation);
                Say(fmt::format("{} {} {}.", sender->nickname, command == "heal" ? "heals" : "revives", target->nickname));
            }
            // The bot has no game: its health is kept here.
            if (target->id == _bot->Id()) {
                _bot->RestoreHealth(target->maxHealth);
                return;
            }
            net->SendRPC(action, MafiaNet::ToGuid(target->owner));
            return;
        }
        // /setspawn: where players are put on entering the world, here (until the server restarts;
        // server.json "spawn" keeps one); /setspawn off: where their game puts them.
        if (command == "setspawn") {
            if (!args.empty() && args[0] == "off") {
                _spawnSet = false;
                Say("Spawn point removed.");
                return;
            }
            std::optional<PlayerSnapshot> sender;
            if (auto *replication = Replication(*this)) {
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
                Say(fmt::format("Spawn point set at {:.0f} {:.0f} {:.0f}: players entering the world come here.", _spawn[0], _spawn[1], _spawn[2]));
                Framework::Logging::GetLogger("AvatarMP")->info("Spawn point: [{:.2f}, {:.2f}, {:.2f}, {:.3f}] (put it in server.json \"spawn\" to keep it)", _spawn[0], _spawn[1], _spawn[2], _spawn[3]);
            }
            return;
        }
        // /time <hour>: the world's time for everyone, held there; /time off: each game its own.
        if (command == "time") {
            if (!args.empty() && args[0] != "off") {
                _timeHour = std::clamp(static_cast<float>(std::atof(args[0].c_str())), 0.0f, 23.99f);
                Say(fmt::format("Time set to {:.1f} h for everyone.", _timeHour));
            }
            else {
                _timeHour = -1.0f;
                Say("Time left to each game.");
            }
            _rulesSent.clear(); // sent again to everyone
            return;
        }
        // /rec list | play <file|latest> [nickname] [loop] [here] | stop | split (features/recording).
        if (command == "rec") {
            _recordingService->HandleCommand(senderNetworkId, args);
            return;
        }
        if (command != "bot") {
            Say(fmt::format("Unknown command /{}", command));
            return;
        }
        _bot->HandleCommand(args);
    }

    void Server::SendRules() {
        static double last = 0.0;
        const double now   = Seconds();
        auto *net          = GetNetworkingEngine()->GetNetworkServer();
        auto *replication  = Replication(*this);
        if (!net || !replication || now - last < 1.0) {
            return;
        }
        last = now;
        const auto config = GetModConfig();
        Shared::RPC::GameRules rules;
        rules.pvp         = config.Get<bool>("pvp") ? 1 : 0;
        rules.shotScale   = static_cast<float>(config.Get<double>("pvp_shot_scale"));
        rules.arrowDamage = static_cast<float>(config.Get<double>("pvp_arrow_damage"));
        rules.hud         = config.Get<bool>("hud") ? 1 : 0;
        rules.timeHour    = _timeHour >= 0.0f ? _timeHour : static_cast<float>(config.Get<double>("time_hour"));
        rules.timeFrozen  = (_timeHour >= 0.0f || config.Get<bool>("time_frozen")) ? 1 : 0;
        rules.ambient     = config.Get<bool>("ambient_npcs") ? 1 : 0;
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
            if (id == _bot->Id() || player->ownerGUID == MafiaNet::UNASSIGNED_PEER_GUID) {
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

    void Server::UpdateInfo() {
        static double last = 0.0;
        const double now   = Seconds();
        auto *replication  = Replication(*this);
        if (!replication || now - last < 2.0) {
            return;
        }
        last = now;
        std::vector<std::string> names;
        replication->GetWorld().ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
            if (player->ownerGUID != MafiaNet::UNASSIGNED_PEER_GUID) { // not the bots, not replays
                names.push_back(player->nickname);
            }
        });
        std::lock_guard lock(_infoMutex);
        _infoPlayers = std::move(names);
    }

    void Server::LogPlayerPositions() {
        static double last = 0.0;
        const double now   = Seconds();
        auto *replication  = Replication(*this);
        if (!replication || now - last < 5.0) {
            return;
        }
        last = now;
        replication->GetWorld().ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
            if (player.Id() != _bot->Id()) {
                Framework::Logging::GetLogger("AvatarMP")->debug("{} at {:.2f} {:.2f} {:.2f}", player->nickname, player->position.x, player->position.y, player->position.z);
            }
        });
    }

    void Server::OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &info, EntityWorld &world) {
        // The connection's avatar: the Framework finishes the connection once it has a viewer.
        auto *replication = Replication(*this);
        if (!replication) {
            return;
        }
        auto player = world.Create<Shared::Entities::PlayerEntity>();
        if (!player) {
            Framework::Logging::GetLogger("AvatarMP")->error("Could not create the avatar of {}", info.nickname);
            return;
        }
        player->ownerGUID   = info.guid;
        player->nickname    = info.nickname;
        player->playerIndex = info.playerIndex;
        // Its reach as the connection's viewer and its own range as an entity others see.
        player->streaming.range = Shared::Entities::PlayerEntity::kStreamRange;
        // Their look from last time.
        {
            std::lock_guard lock(_looksMutex);
            if (const auto it = _looks.find(info.nickname); it != _looks.end()) {
                player->look = it->second;
            }
        }
        replication->SetViewer(info.guid, player);
        Framework::Logging::GetLogger("AvatarMP")->info("{} joined", info.nickname);
    }

    void Server::OnChatMessage(uint64_t senderNetworkId, const std::string &text, EntityWorld &world) {
        // Every line goes to everyone, under its author's nickname.
        auto *net = GetNetworkingEngine()->GetNetworkServer();
        Framework::Networking::RPC::ChatMessage message;
        if (const auto player = world.Read<Shared::Entities::PlayerEntity>(senderNetworkId)) {
            message.author = player->nickname;
        }
        else {
            message.author = "?";
        }
        message.text = text;
        net->BroadcastRPC(message);
        Framework::Logging::GetLogger("Chat")->info("{}: {}", message.author, text);
    }

    void Server::OnPlayerDisconnect(MafiaNet::PeerGuid, EntityWorld &) {
        Framework::Logging::GetLogger("AvatarMP")->info("Player disconnected");
    }
} // namespace AvatarMP
