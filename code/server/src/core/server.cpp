#include "server.h"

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
    namespace {
        Framework::Networking::Replication::ReplicationManager *Replication(Framework::Integrations::Server::Instance &server) {
            auto *net = server.GetNetworkingEngine()->GetNetworkServer();
            return net ? net->GetReplicationManager() : nullptr;
        }

        double Seconds() {
            return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        // What the tick reads of a player, copied out of its handle: a handle is held by one scope
        // and the world is asked for nothing else meanwhile.
        struct PlayerSnapshot {
            uint64_t id = 0;
            std::string nickname;
            MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
            glm::vec3 position {0.0f};
            glm::vec3 velocity {0.0f};
            glm::quat rotation = glm::identity<glm::quat>();
            uint8_t crouched  = 0;
            uint8_t airType   = 0;
            uint8_t traversal = 0;
            uint8_t charged   = 0;
            uint16_t jumps    = 0;
            Shared::Entities::PlayerLook look;
            Shared::Entities::PlayerWeapon weapon;
            Shared::Entities::PlayerMount mount;
            float health    = -1.0f;
            float maxHealth = 0.0f;
        };

        PlayerSnapshot Snapshot(const Shared::Entities::PlayerEntity &player) {
            PlayerSnapshot snapshot;
            snapshot.id        = const_cast<Shared::Entities::PlayerEntity &>(player).GetNetworkID();
            snapshot.nickname  = player.nickname;
            snapshot.owner     = player.ownerGUID;
            snapshot.position  = player.position;
            snapshot.velocity  = player.velocity;
            snapshot.rotation  = player.rotation;
            snapshot.crouched  = player.crouched;
            snapshot.airType   = player.airType;
            snapshot.traversal = player.traversal;
            snapshot.charged   = player.charged;
            snapshot.jumps     = player.jumps;
            snapshot.look      = player.look;
            snapshot.weapon    = player.weapon;
            snapshot.mount     = player.mount;
            snapshot.health    = player.health;
            snapshot.maxHealth = player.maxHealth;
            return snapshot;
        }
    } // namespace

    void Server::PostInit() {
        _recordingService = std::make_unique<Features::Recording::RecordingService>(*this, [this](const std::string &text) {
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
                    OnAnimationState(senderId, part, data);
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
                    if (senderId == _anchorId && _botMode == BotMode::Follow) {
                        _botShots.emplace_back(at, entries);
                    }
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
                if (payload.targetId == _botId.load()) {
                    PostToTick([this, targetId = payload.targetId, amount = payload.amount]() {
                        if (targetId != _botId.load() || _botHealth <= 0.0f) {
                            return;
                        }
                        _botHealth = std::max(0.0f, _botHealth - amount);
                        if (_botHealth <= 0.0f) {
                            _botDiedAt = Seconds();
                            Say("The bot is down (back in 5 s).");
                        }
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
                    if (senderId == _anchorId && _botMode == BotMode::Follow) {
                        _botArrows.emplace_back(at, entries);
                    }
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
        UpdateBot();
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
                HandleCommand(_anchorId, word, args);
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
            // tp <x> <y> <z> [heading]: the anchor player teleported there by their game (a recording
            // replayed where it was made, on its own terrain, rather than moved beside them).
            else if (word == "tp" && args.size() >= 3) {
                auto *net         = GetNetworkingEngine()->GetNetworkServer();
                auto *replication = Replication(*this);
                if (!net || !replication) {
                    continue;
                }
                std::optional<PlayerSnapshot> anchor;
                if (const auto player = replication->GetWorld().Read<Shared::Entities::PlayerEntity>(_anchorId)) {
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

    void Server::UpdateBot() {
        auto *replication = Replication(*this);
        if (!replication) {
            return;
        }
        auto &world = replication->GetWorld();
        // The first real player that has sent a position.
        std::optional<PlayerSnapshot> anchor;
        world.ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
            if (player.Id() != _botId.load() && player->ownerGUID != MafiaNet::UNASSIGNED_PEER_GUID && player->position != glm::vec3(0.0f)) {
                anchor = Snapshot(*player);
                return Framework::Networking::Replication::Walk::Stop;
            }
            return Framework::Networking::Replication::Walk::Continue;
        });
        const auto remove = [&]() {
            if (const uint64_t botId = _botId.exchange(0); botId && world.Destroy(botId)) {
                Framework::Logging::GetLogger("AvatarMP")->info("Bot removed");
            }
            _botTrail.clear();
            if (_twinId) {
                world.Destroy(_twinId);
            }
            _twinId = 0;
        };
        if (!anchor) {
            remove();
            return;
        }

        const double now = Seconds();
        if (_anchorId != anchor->id) {
            _anchorId = anchor->id;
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

        // The bot as it is to be this tick.
        PlayerSnapshot shown;
        shown.position  = pose.position;
        shown.velocity  = pose.velocity;
        shown.rotation  = pose.rotation;
        shown.crouched  = pose.crouched;
        shown.airType   = pose.airType;
        shown.traversal = pose.traversal;
        shown.charged   = pose.charged;
        shown.jumps     = pose.jumps;
        shown.look      = anchor->look;
        shown.weapon    = anchor->weapon;
        shown.mount     = pose.mount;
        shown.maxHealth = anchor->maxHealth;
        if (_botItemsOn) {
            shown.look.known     = 1;
            shown.look.itemCount = 0;
            for (const auto &item : _botItems) {
                if (shown.look.itemCount < Shared::Entities::PlayerLook::kMaxItems) {
                    std::memcpy(shown.look.items[shown.look.itemCount++], item.data(), 16);
                }
            }
        }
        if (_botLook >= 0 && _botLook <= 1) {
            shown.look.known  = 1;
            shown.look.isMale = static_cast<uint8_t>(_botLook);
            std::copy(std::begin(_botFace), std::end(_botFace), std::begin(shown.look.facial));
        }
        {
            Framework::Networking::Replication::Ref<Shared::Entities::PlayerEntity> bot;
            if (const uint64_t botId = _botId.load()) {
                bot = world.Write<Shared::Entities::PlayerEntity>(botId);
            }
            if (!bot) {
                bot = world.Create<Shared::Entities::PlayerEntity>();
                if (!bot) {
                    return;
                }
                bot->nickname        = "Bot";
                bot->streaming.range = Shared::Entities::PlayerEntity::kStreamRange;
                _botId        = bot.Id();
                // A new bot starts with full health.
                _botHealth = -1.0f;
                _botDiedAt = 0.0;
                Framework::Logging::GetLogger("AvatarMP")->info("Bot created near {}", anchor->nickname);
            }
            // Its own health (PvP test): the player's maximum at first, down when shot, back 5 s after.
            if (_botHealth < 0.0f && anchor->health > 0.0f) {
                _botHealth = anchor->health;
            }
            if (_botHealth <= 0.0f && _botDiedAt > 0.0 && now - _botDiedAt > 5.0) {
                _botHealth = anchor->health > 0.0f ? anchor->health : 100.0f;
                _botDiedAt = 0.0;
            }
            shown.health   = _botHealth;
            bot->position  = shown.position;
            bot->velocity  = shown.velocity;
            bot->rotation  = shown.rotation;
            bot->crouched  = shown.crouched;
            bot->airType   = shown.airType;
            bot->traversal = shown.traversal;
            bot->charged   = shown.charged;
            bot->jumps     = shown.jumps;
            bot->look      = shown.look;
            bot->health    = shown.health;
            bot->maxHealth = shown.maxHealth;
            bot->weapon    = shown.weapon;
            bot->mount     = shown.mount;
        }
        // Its twin (test): the same character 1.5 m to its side, changing with it.
        if (!_botTwin) {
            if (_twinId) {
                world.Destroy(_twinId);
            }
            _twinId = 0;
        }
        else {
            Framework::Networking::Replication::Ref<Shared::Entities::PlayerEntity> twin;
            if (_twinId) {
                twin = world.Write<Shared::Entities::PlayerEntity>(_twinId);
            }
            if (!twin) {
                twin = world.Create<Shared::Entities::PlayerEntity>();
                if (twin) {
                    twin->nickname        = "Bot 2";
                    twin->streaming.range = Shared::Entities::PlayerEntity::kStreamRange;
                    _twinId        = twin.Id();
                }
            }
            if (twin) {
                twin->position  = shown.position + shown.rotation * glm::vec3(1.5f, 0.0f, 0.0f);
                twin->velocity  = shown.velocity;
                twin->rotation  = shown.rotation;
                twin->crouched  = shown.crouched;
                twin->airType   = shown.airType;
                twin->traversal = shown.traversal;
                twin->charged   = shown.charged;
                twin->jumps     = shown.jumps;
                twin->look      = shown.look;
                twin->health    = shown.health;
                twin->maxHealth = shown.maxHealth;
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
            if (target->id == _botId.load()) {
                _botHealth = target->maxHealth > 0.0f ? target->maxHealth : 100.0f;
                _botDiedAt = 0.0;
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
            Say("/bot follow | stand | record | stop | play | off | look [male|female]   -   /rec list | play | stop | split   -   also /tp <name>, /heal [name], /revive <name>, /time <hour>|off");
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
        struct Newcomer {
            MafiaNet::PeerGuid owner;
            std::string nickname;
        };
        std::vector<Newcomer> newcomers;
        replication->GetWorld().ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
            const uint64_t id = player.Id();
            if (id == _botId.load() || player->ownerGUID == MafiaNet::UNASSIGNED_PEER_GUID) {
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
            if (player.Id() != _botId.load()) {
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
