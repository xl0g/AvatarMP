#include "server.h"

#include "shared/entities/player_entity.h"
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
    void Server::PostInit() {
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
        if (auto *net = GetNetworkingEngine()->GetNetworkServer()) {
            net->RegisterRPC<Shared::RPC::AnimationState>([this, net](const Shared::RPC::AnimationState &payload, MafiaNet::Packet *packet) {
                auto *repl   = net->GetReplicationManager();
                auto *sender = repl ? repl->GetViewer(MafiaNet::ToPeerGuid(packet->guid)) : nullptr;
                if (!sender || payload.data.empty()) {
                    return;
                }
                Shared::RPC::AnimationState relayed;
                relayed.playerId = sender->GetNetworkID();
                relayed.part     = payload.part > 2 ? 0 : payload.part; // 2: movement block
                relayed.data     = payload.data;
                net->BroadcastRPC(relayed, MafiaNet::Priority::High, MafiaNet::Reliability::UnreliableSequenced, packet->guid, Framework::Networking::Channel::Presentation);
                OnAnimationState(relayed.playerId, relayed.part, payload.data);
            });
            // A player's gun shots go to everyone else; the bot keeps the ones it replays.
            net->RegisterRPC<Shared::RPC::Shots>([this, net](const Shared::RPC::Shots &payload, MafiaNet::Packet *packet) {
                auto *repl   = net->GetReplicationManager();
                auto *sender = repl ? repl->GetViewer(MafiaNet::ToPeerGuid(packet->guid)) : nullptr;
                if (!sender || payload.entries.empty()) {
                    return;
                }
                Shared::RPC::Shots relayed;
                relayed.playerId = sender->GetNetworkID();
                relayed.entries  = payload.entries;
                net->BroadcastRPC(relayed, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, packet->guid, Framework::Networking::Channel::Presentation);
                if (relayed.playerId == _anchorId && _botMode == BotMode::Follow) {
                    _botShots.emplace_back(std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(), payload.entries);
                }
            });
            // PvP: damage the shooter's game saw on its character of the victim goes to the victim's
            // game. The bot keeps a health of its own (test).
            net->RegisterRPC<Shared::RPC::Damage>([this, net](const Shared::RPC::Damage &payload, MafiaNet::Packet *packet) {
                auto *repl   = net->GetReplicationManager();
                auto *sender = repl ? repl->GetViewer(MafiaNet::ToPeerGuid(packet->guid)) : nullptr;
                auto *target = repl ? dynamic_cast<Shared::Entities::PlayerEntity *>(repl->GetEntityByNetworkID(payload.targetId)) : nullptr;
                if (!sender || !target || payload.amount <= 0.0f || payload.amount > 10000.0f) {
                    return;
                }
                if (target->GetNetworkID() == _botId) {
                    if (_botHealth > 0.0f) {
                        _botHealth = std::max(0.0f, _botHealth - payload.amount);
                        if (_botHealth <= 0.0f) {
                            _botDiedAt = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
                            Say("The bot is down (back in 5 s).");
                        }
                    }
                    return;
                }
                Shared::RPC::Damage forwarded;
                forwarded.targetId = target->GetNetworkID();
                forwarded.sourceId = sender->GetNetworkID();
                forwarded.amount   = payload.amount;
                net->SendRPC(forwarded, MafiaNet::ToGuid(target->ownerGUID));
                Framework::Logging::GetLogger("AvatarMP")->info("{} hit {} for {:.0f}", static_cast<Shared::Entities::PlayerEntity *>(sender)->nickname, target->nickname, payload.amount);
            });
            // Arrows likewise.
            net->RegisterRPC<Shared::RPC::Arrows>([this, net](const Shared::RPC::Arrows &payload, MafiaNet::Packet *packet) {
                auto *repl   = net->GetReplicationManager();
                auto *sender = repl ? repl->GetViewer(MafiaNet::ToPeerGuid(packet->guid)) : nullptr;
                if (!sender || payload.entries.empty()) {
                    return;
                }
                Shared::RPC::Arrows relayed;
                relayed.playerId = sender->GetNetworkID();
                relayed.entries  = payload.entries;
                net->BroadcastRPC(relayed, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, packet->guid, Framework::Networking::Channel::Presentation);
                if (relayed.playerId == _anchorId && _botMode == BotMode::Follow) {
                    _botArrows.emplace_back(std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(), payload.entries);
                }
            });
            // A player's look from the appearance editor: kept, and sent to everyone.
            net->RegisterRPC<Shared::RPC::SetLook>([this, net](const Shared::RPC::SetLook &payload, MafiaNet::Packet *packet) {
                auto *repl   = net->GetReplicationManager();
                auto *player = repl ? dynamic_cast<Shared::Entities::PlayerEntity *>(repl->GetViewer(MafiaNet::ToPeerGuid(packet->guid))) : nullptr;
                if (!player) {
                    return;
                }
                player->look           = payload.look;
                player->look.known     = 1;
                _looks[player->nickname] = player->look;
                player->ForceState();
                Framework::Logging::GetLogger("AvatarMP")->info("{} changed their look ({}, {} items)", player->nickname, player->look.isMale ? "male" : "female", player->look.itemCount);
            });
        }

        Framework::Logging::GetLogger("AvatarMP")->info("Server ready");
    }

    void Server::PreShutdown() {
        Framework::Logging::GetLogger("AvatarMP")->info("Server shutting down");
    }

    namespace {
        Framework::Networking::Replication::ReplicationManager *Replication(Framework::Integrations::Server::Instance &server) {
            auto *net = server.GetNetworkingEngine()->GetNetworkServer();
            return net ? net->GetReplicationManager() : nullptr;
        }

        double Seconds() {
            return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }
    } // namespace

    void Server::PostUpdate() {
        RunTestCommands();
        UpdateBot();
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
            if (word == "bot") {
                OnChatCommand(_anchorId, "", "bot", args);
            }
            else if (word == "items") {
                _botItems.clear();
                for (const auto &hex : args) {
                    if (hex.size() != 32) {
                        continue;
                    }
                    std::array<uint8_t, 16> guid {};
                    // As item_catalog.txt prints them: the GUID's first qword, then its second.
                    const uint64_t high = std::stoull(hex.substr(0, 16), nullptr, 16), low = std::stoull(hex.substr(16), nullptr, 16);
                    std::memcpy(guid.data(), &high, 8);
                    std::memcpy(guid.data() + 8, &low, 8);
                    _botItems.push_back(guid);
                }
                _botItemsOn = !_botItems.empty();
            }
            Framework::Logging::GetLogger("AvatarMP")->info("test: {}", line);
        }
    }

    void Server::UpdateBot() {
        auto *replication = Replication(*this);
        if (!replication) {
            return;
        }
        // The first real player that has sent a position.
        Shared::Entities::PlayerEntity *anchor = nullptr;
        replication->ForEachEntity([&](Framework::Networking::Replication::NetworkEntity *entity) {
            auto *player = dynamic_cast<Shared::Entities::PlayerEntity *>(entity);
            if (!anchor && player && player->GetNetworkID() != _botId && player->ownerGUID != MafiaNet::UNASSIGNED_PEER_GUID && player->position != glm::vec3(0.0f)) {
                anchor = player;
            }
        });
        auto *bot         = _botId ? dynamic_cast<Shared::Entities::PlayerEntity *>(replication->GetEntityByNetworkID(_botId)) : nullptr;
        const auto remove = [&]() {
            if (bot) {
                replication->DestroyEntity(bot);
                bot = nullptr;
                Framework::Logging::GetLogger("AvatarMP")->info("Bot removed");
            }
            _botId = 0;
            _botTrail.clear();
            if (auto *twin = _twinId ? replication->GetEntityByNetworkID(_twinId) : nullptr) {
                replication->DestroyEntity(twin);
            }
            _twinId = 0;
        };
        if (!anchor) {
            remove();
            return;
        }

        const double now = Seconds();
        if (_anchorId != anchor->GetNetworkID()) {
            _anchorId = anchor->GetNetworkID();
            for (int part = 0; part < 2; ++part) {
                _anchorAnimation[part].clear();
                _anchorAnimationAll[part].reset();
            }
        }
        const TrailPose current {now, anchor->position, anchor->velocity, anchor->rotation, anchor->crouched, anchor->airType, anchor->traversal, anchor->charged, anchor->jumps, _anchorAnimationAll[0], anchor->mount, _anchorAnimationAll[1]};
        const auto changed = [&](const TrailPose &last) {
            return last.position != current.position || last.rotation != current.rotation || last.crouched != current.crouched || last.airType != current.airType || last.traversal != current.traversal
                || last.jumps != current.jumps || last.animation != current.animation || !(last.mount == current.mount) || last.mountAnimation != current.mountAnimation;
        };
        if (_standRequested) {
            _standRequested = false;
            _standPose      = current;
            _standPose.mount    = {};
            _standPose.velocity = glm::vec3(0.0f);
            _standPose.mountAnimation.reset();
        }
        const bool moved = _botTrail.empty() || changed(_botTrail.back());
        if (moved) {
            _botTrail.push_back(current);
        }
        if (_recordingNow) {
            if (_recording.empty() || moved) {
                TrailPose recorded = current;
                recorded.time      = now - _recordingStartedAt;
                _recording.push_back(recorded);
            }
            if (now - _recordingStartedAt > kMaxRecordingSeconds) {
                _recordingNow = false;
                Say(fmt::format("Recording stopped at {:.0f} s ({} poses). /bot play to replay it.", kMaxRecordingSeconds, _recording.size()));
            }
        }

        // A path is recorded with no bot out too.
        if (_botMode == BotMode::Off) {
            remove();
            return;
        }

        // The pose to show: the live trail 3 s late, or the recording there and back again.
        TrailPose pose {};
        if (_botMode == BotMode::Play && _recording.size() > 1) {
            const double length = _recording.back().time;
            double t            = std::fmod(now - _playStartedAt, 2.0 * length);
            const bool back     = t > length;
            if (back) {
                t = 2.0 * length - t;
            }
            size_t i = 0;
            while (i + 1 < _recording.size() && _recording[i + 1].time <= t) {
                ++i;
            }
            pose = _recording[i];
            if (back) {
                // Walking the path backwards: facing and velocity turn round.
                pose.rotation = glm::angleAxis(3.14159265f, glm::vec3(0.0f, 1.0f, 0.0f)) * pose.rotation;
                pose.velocity = -pose.velocity;
            }
        }
        else if (_botMode == BotMode::Stand) {
            pose = _standPose;
        }
        else {
            const double replayAt = now - kBotDelaySeconds;
            while (_botTrail.size() > 1 && _botTrail[1].time <= replayAt) {
                _botTrail.pop_front();
            }
            if (_botTrail.front().time > replayAt) {
                return; // not enough of the player's path yet
            }
            pose = _botTrail.front();
        }

        if (!bot) {
            bot = replication->CreateEntity<Shared::Entities::PlayerEntity>();
            if (!bot) {
                return;
            }
            bot->nickname = "Bot";
            _botId        = bot->GetNetworkID();
            // A new bot starts with full health.
            _botHealth = -1.0f;
            _botDiedAt = 0.0;
            Framework::Logging::GetLogger("AvatarMP")->info("Bot created near {}", anchor->nickname);
        }
        bot->position = pose.position;
        bot->velocity = pose.velocity;
        bot->rotation  = pose.rotation;
        bot->crouched  = pose.crouched;
        bot->airType   = pose.airType;
        bot->traversal = pose.traversal;
        bot->charged   = pose.charged;
        bot->jumps     = pose.jumps;
        bot->look      = anchor->look;
        // Its own health (PvP test): the player's maximum at first, down when shot, back 5 s after.
        if (_botHealth < 0.0f && anchor->health > 0.0f) {
            _botHealth = anchor->health;
        }
        if (_botHealth <= 0.0f && _botDiedAt > 0.0 && now - _botDiedAt > 5.0) {
            _botHealth = anchor->health > 0.0f ? anchor->health : 100.0f;
            _botDiedAt = 0.0;
        }
        bot->health    = _botHealth;
        bot->maxHealth = anchor->maxHealth;
        bot->weapon    = anchor->weapon;
        if (_botItemsOn) {
            bot->look.known     = 1;
            bot->look.itemCount = 0;
            for (const auto &item : _botItems) {
                if (bot->look.itemCount < Shared::Entities::PlayerLook::kMaxItems) {
                    std::memcpy(bot->look.items[bot->look.itemCount++], item.data(), 16);
                }
            }
        }
        if (_botLook >= 0 && _botLook <= 1) {
            bot->look.known  = 1;
            bot->look.isMale = static_cast<uint8_t>(_botLook);
            std::copy(std::begin(_botFace), std::end(_botFace), std::begin(bot->look.facial));
        }
        // Its twin (test): the same character 1.5 m to its side, changing with it.
        {
            auto *twin = _twinId ? dynamic_cast<Shared::Entities::PlayerEntity *>(replication->GetEntityByNetworkID(_twinId)) : nullptr;
            if (!_botTwin) {
                if (twin) {
                    replication->DestroyEntity(twin);
                }
                _twinId = 0;
            }
            else {
                if (!twin) {
                    twin = replication->CreateEntity<Shared::Entities::PlayerEntity>();
                    if (twin) {
                        twin->nickname = "Bot 2";
                        _twinId        = twin->GetNetworkID();
                    }
                }
                if (twin) {
                    twin->position  = bot->position + bot->rotation * glm::vec3(1.5f, 0.0f, 0.0f);
                    twin->velocity  = bot->velocity;
                    twin->rotation  = bot->rotation;
                    twin->crouched  = bot->crouched;
                    twin->airType   = bot->airType;
                    twin->traversal = bot->traversal;
                    twin->charged   = bot->charged;
                    twin->jumps     = bot->jumps;
                    twin->look      = bot->look;
                    twin->health    = bot->health;
                    twin->maxHealth = bot->maxHealth;
                }
            }
        }
        // The shots the player fired then.
        if (_botMode == BotMode::Follow) {
            const double shotsAt = now - kBotDelaySeconds;
            auto *net            = GetNetworkingEngine()->GetNetworkServer();
            while (!_botShots.empty() && _botShots.front().first <= shotsAt) {
                if (net) {
                    Shared::RPC::Shots message;
                    message.playerId = _botId;
                    message.entries  = _botShots.front().second;
                    net->BroadcastRPC(message, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, MafiaNet::UNASSIGNED_RAKNET_GUID, Framework::Networking::Channel::Presentation);
                }
                _botShots.pop_front();
            }
            while (!_botArrows.empty() && _botArrows.front().first <= shotsAt) {
                if (net) {
                    Shared::RPC::Arrows message;
                    message.playerId = _botId;
                    message.entries  = _botArrows.front().second;
                    net->BroadcastRPC(message, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, MafiaNet::UNASSIGNED_RAKNET_GUID, Framework::Networking::Channel::Presentation);
                }
                _botArrows.pop_front();
            }
        }
        // Its animation as the player's was then, to everyone (the player sees their own copy).
        bot->mount = pose.mount;
        const std::shared_ptr<const std::string> *animations[2] {&pose.animation, &pose.mountAnimation};
        for (uint8_t part = 0; part < 2; ++part) {
            const auto &animation = *animations[part];
            if (animation && animation.get() != _botAnimationSent[part]) {
                _botAnimationSent[part] = animation.get();
                if (auto *net = GetNetworkingEngine()->GetNetworkServer()) {
                    Shared::RPC::AnimationState message;
                    message.playerId = _botId;
                    message.part     = part;
                    message.data     = *animation;
                    net->BroadcastRPC(message, MafiaNet::Priority::High, MafiaNet::Reliability::UnreliableSequenced, MafiaNet::UNASSIGNED_RAKNET_GUID, Framework::Networking::Channel::Presentation);
                }
            }
        }
    }

    void Server::OnAnimationState(uint64_t senderId, uint8_t part, const std::string &data) {
        if (senderId != _anchorId || data.size() < 6 || part > 1) {
            return;
        }
        // stance, count, then {index, size, bytes} records (shared/rpc/animation_state.h).
        const auto *p   = reinterpret_cast<const uint8_t *>(data.data());
        const auto *end = p + data.size();
        int32_t stance = 0;
        std::memcpy(&stance, p, 4);
        if (part == 0) {
            _anchorStance = stance;
        }
        auto &records_ = _anchorAnimation[part];
        uint16_t count = 0;
        std::memcpy(&count, p + 4, 2);
        p += 6;
        for (uint16_t i = 0; i < count && p + 4 <= end; ++i) {
            uint16_t index = 0, size = 0;
            std::memcpy(&index, p, 2);
            std::memcpy(&size, p + 2, 2);
            p += 4;
            if (p + size > end) {
                break;
            }
            records_[index].assign(reinterpret_cast<const char *>(p), size);
            p += size;
        }
        auto all = std::make_shared<std::string>();
        all->append(reinterpret_cast<const char *>(&stance), 4);
        const auto records = static_cast<uint16_t>(records_.size());
        all->append(reinterpret_cast<const char *>(&records), 2);
        for (const auto &[index, bytes] : records_) {
            const auto size = static_cast<uint16_t>(bytes.size());
            all->append(reinterpret_cast<const char *>(&index), 2);
            all->append(reinterpret_cast<const char *>(&size), 2);
            all->append(bytes);
        }
        _anchorAnimationAll[part] = std::move(all);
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

    void Server::OnChatCommand(uint64_t senderNetworkId, const std::string &, const std::string &command, const std::vector<std::string> &args) {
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
            Shared::Entities::PlayerEntity *sender = nullptr, *named = nullptr;
            const std::string wanted = args.empty() ? "" : lower(args[0]);
            replication->ForEachEntity([&](Framework::Networking::Replication::NetworkEntity *entity) {
                auto *player = dynamic_cast<Shared::Entities::PlayerEntity *>(entity);
                if (!player) {
                    return;
                }
                if (player->GetNetworkID() == senderNetworkId) {
                    sender = player;
                }
                // A name, or its start.
                if (!wanted.empty() && !named && lower(player->nickname).rfind(wanted, 0) == 0) {
                    named = player;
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
            Shared::Entities::PlayerEntity *target = nullptr;
            if (command == "tp") {
                if (!named || named == sender) {
                    Say("/tp <name>: to that player.");
                    return;
                }
                target      = sender;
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
                target      = named ? named : sender;
                action.kind = command == "heal" ? Shared::RPC::PlayerAction::Heal : Shared::RPC::PlayerAction::Revive;
                action.position[0] = target->position.x;
                action.position[1] = target->position.y;
                action.position[2] = target->position.z;
                action.heading     = headingOf(target->rotation);
                Say(fmt::format("{} {} {}.", sender->nickname, command == "heal" ? "heals" : "revives", target->nickname));
            }
            // The bot has no game: its health is kept here.
            if (target->GetNetworkID() == _botId) {
                _botHealth = target->maxHealth > 0.0f ? target->maxHealth : 100.0f;
                _botDiedAt = 0.0;
                return;
            }
            net->SendRPC(action, MafiaNet::ToGuid(target->ownerGUID));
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
            Shared::Entities::PlayerEntity *sender = nullptr;
            Replication(*this)->ForEachEntity([&](Framework::Networking::Replication::NetworkEntity *entity) {
                auto *player = dynamic_cast<Shared::Entities::PlayerEntity *>(entity);
                if (player && player->GetNetworkID() == senderNetworkId) {
                    sender = player;
                }
            });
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
        if (command != "bot") {
            Say(fmt::format("Unknown command /{}", command));
            return;
        }
        const std::string what = args.empty() ? "" : args[0];
        if (what == "record") {
            _recording.clear();
            _recordingNow       = true;
            _recordingStartedAt = Seconds();
            Say("Recording your path: walk, run, stop, turn... then /bot stop.");
        }
        else if (what == "stop") {
            _recordingNow = false;
            Say(fmt::format("Recorded {:.1f} s ({} poses). /bot play to replay it.", _recording.empty() ? 0.0 : _recording.back().time, _recording.size()));
        }
        else if (what == "play") {
            if (_recording.size() < 2) {
                Say("Nothing recorded yet: /bot record first.");
                return;
            }
            _recordingNow  = false;
            _botMode       = BotMode::Play;
            _playStartedAt = Seconds();
            Say("The bot replays the recorded path, there and back again.");
        }
        else if (what == "follow") {
            _botMode = BotMode::Follow;
            _botTrail.clear();
            _botHealth = -1.0f;
            _botDiedAt = 0.0;
            Say("The bot follows your path 3 s late.");
        }
        else if (what == "stand") {
            _botMode        = BotMode::Stand;
            _standRequested = true;
            _botHealth      = -1.0f;
            _botDiedAt      = 0.0;
            Say("The bot stands still where you are now (step away to see it).");
        }
        else if (what == "twin") {
            _botTwin = !(args.size() > 1 && args[1] == "off");
            Say(_botTwin ? "A second bot stands beside the first and changes with it." : "Second bot removed.");
        }
        else if (what == "off") {
            _botMode = BotMode::Off;
            _botTwin = false;
            Say("Bot removed.");
        }
        else if (what == "look") {
            // Test: the bot looks like you, or the other gender with a random face.
            const std::string how = args.size() > 1 ? args[1] : "";
            _botLook              = how == "male" ? 1 : (how == "female" ? 0 : -1);
            for (auto &value : _botFace) {
                value = static_cast<float>(std::rand()) / static_cast<float>(RAND_MAX);
            }
            Say(_botLook < 0 ? "The bot looks like you." : fmt::format("The bot is {} with a random face.", how));
        }
        else {
            Say("/bot follow | stand | record | stop | play | off | look [male|female]   -   also /tp <name>, /heal [name], /revive <name>, /time <hour>|off");
        }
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
        replication->ForEachEntity([&](Framework::Networking::Replication::NetworkEntity *entity) {
            auto *player = dynamic_cast<Shared::Entities::PlayerEntity *>(entity);
            if (!player || player->GetNetworkID() == _botId || player->ownerGUID == MafiaNet::UNASSIGNED_PEER_GUID) {
                return;
            }
            const uint64_t id = player->GetNetworkID();
            present.push_back(id);
            // Once in the world (a position sent).
            if (player->position != glm::vec3(0.0f) && std::find(_rulesSent.begin(), _rulesSent.end(), id) == _rulesSent.end()) {
                net->SendRPC(rules, MafiaNet::ToGuid(player->ownerGUID));
                _rulesSent.push_back(id);
                Framework::Logging::GetLogger("AvatarMP")->info("Rules sent to {} (pvp {}, shot scale {:.2f}, arrow {:.0f}, hud {})", player->nickname, rules.pvp, rules.shotScale, rules.arrowDamage, rules.hud);
            }
        });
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
        replication->ForEachEntity([&](Framework::Networking::Replication::NetworkEntity *entity) {
            auto *player = dynamic_cast<Shared::Entities::PlayerEntity *>(entity);
            if (player && player->GetNetworkID() != _botId) {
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
        replication->ForEachEntity([&](Framework::Networking::Replication::NetworkEntity *entity) {
            auto *player = dynamic_cast<Shared::Entities::PlayerEntity *>(entity);
            if (player && player->GetNetworkID() != _botId) {
                Framework::Logging::GetLogger("AvatarMP")->debug("{} at {:.2f} {:.2f} {:.2f}", player->nickname, player->position.x, player->position.y, player->position.z);
            }
        });
    }

    void Server::OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &info) {
        // The connection's avatar: the Framework finishes the connection once it has a viewer.
        auto *net         = GetNetworkingEngine()->GetNetworkServer();
        auto *replication = net ? net->GetReplicationManager() : nullptr;
        if (!replication) {
            return;
        }
        auto *player = replication->CreateEntity<Shared::Entities::PlayerEntity>();
        if (!player) {
            Framework::Logging::GetLogger("AvatarMP")->error("Could not create the avatar of {}", info.nickname);
            return;
        }
        player->ownerGUID   = info.guid;
        player->nickname    = info.nickname;
        player->playerIndex = info.playerIndex;
        // Their look from last time.
        if (const auto it = _looks.find(info.nickname); it != _looks.end()) {
            player->look = it->second;
        }
        replication->SetViewer(info.guid, player);
        Framework::Logging::GetLogger("AvatarMP")->info("{} joined", info.nickname);
    }

    void Server::OnChatMessage(uint64_t senderNetworkId, const std::string &text) {
        // Every line goes to everyone, under its author's nickname.
        auto *net         = GetNetworkingEngine()->GetNetworkServer();
        auto *replication = net ? net->GetReplicationManager() : nullptr;
        auto *player      = replication ? dynamic_cast<Shared::Entities::PlayerEntity *>(replication->GetEntityByNetworkID(senderNetworkId)) : nullptr;
        Framework::Networking::RPC::ChatMessage message;
        message.author = player ? player->nickname : "?";
        message.text   = text;
        net->BroadcastRPC(message);
        Framework::Logging::GetLogger("Chat")->info("{}: {}", message.author, text);
    }

    void Server::OnPlayerDisconnect(MafiaNet::PeerGuid guid) {
        Framework::Logging::GetLogger("AvatarMP")->info("Player disconnected");
    }
} // namespace AvatarMP
