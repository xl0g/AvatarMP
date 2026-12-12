#include "commands_module.h"

#include "core/module_support.h"
#include "core/server.h"
#include "features/api/api_module.h"
#include "features/bot/bot_module.h"
#include "features/player/player_snapshot.h"
#include "features/recording/recording_service.h"
#include "features/rules/rules_module.h"
#include "features/security/security_module.h"
#include "features/security/server_player.h"
#include "features/world/world_module.h"

#include "shared/features/player/player_entity.h"
#include "shared/rpc/player_action.h"

#include <logging/logger.h>
#include <networking/network_server.h>
#include <networking/replication/replication_manager.h>
#include <networking/rpc/chat_message.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <sstream>

namespace AvatarMP::Features::Commands {
    namespace {
        constexpr size_t kMaxChatLine = 512;
    }

    using Player::PlayerSnapshot;
    using Player::Snapshot;

    CommandsModule::CommandsModule(Server &server, Api::ApiModule &api, Bot::BotModule &bot, Rules::RulesModule &rules, Recording::RecordingService &recording, World::WorldModule &world)
        : _server(server), _api(api), _bot(bot), _rules(rules), _recording(recording), _world(world) {}

    void CommandsModule::Say(const std::string &text) {
        if (auto *net = _server.GetNetworkingEngine()->GetNetworkServer()) {
            Framework::Networking::RPC::ChatMessage message;
            message.author = "Server";
            message.text   = text;
            net->BroadcastRPC(message);
        }
        Framework::Logging::GetLogger("Chat")->info("Server: {}", text);
    }

    void CommandsModule::OnChatMessage(uint64_t senderNetworkId, const std::string &text, Framework::Networking::Replication::World &world) {
        // Every line goes to everyone, under its author's nickname, within the author's budget.
        auto *net = _server.GetNetworkingEngine()->GetNetworkServer();
        Framework::Networking::RPC::ChatMessage message;
        MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
        if (const auto player = world.Read<Shared::Entities::PlayerEntity>(senderNetworkId)) {
            message.author = player->nickname;
            owner          = player->ownerGUID;
        }
        else {
            return;
        }
        if (!_server.GetSecurity().Allow(owner, Security::Budget::Chat)) {
            return;
        }
        message.text = text.substr(0, kMaxChatLine);
        net->BroadcastRPC(message);
        Framework::Logging::GetLogger("Chat")->info("{}: {}", message.author, text);
    }

    void CommandsModule::OnChatCommand(uint64_t senderNetworkId, const std::string &command, const std::vector<std::string> &args) {
        auto *replication = Replication(_server);
        if (!replication) {
            return;
        }
        MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
        if (const auto player = replication->GetWorld().Read<Shared::Entities::PlayerEntity>(senderNetworkId)) {
            owner = player->ownerGUID;
        }
        if (owner == MafiaNet::UNASSIGNED_PEER_GUID || !_server.GetSecurity().Allow(owner, Security::Budget::Command)) {
            return;
        }
        // The commands work on the bot's and the session's state, which the tick thread keeps.
        _server.PostToTick([this, senderNetworkId, command, args]() {
            HandleCommand(senderNetworkId, command, args, false);
        });
    }

    void CommandsModule::OnConsoleCommand(const std::string &command, const std::vector<std::string> &args) {
        const std::string name = !command.empty() && command[0] == '/' ? command.substr(1) : command;
        if (name.empty()) {
            return;
        }
        _server.PostToTick([this, name, args]() {
            HandleCommand(Security::SecurityModule::kConsole, name, args, true);
        });
    }

    void CommandsModule::Tell(uint64_t playerId, const std::string &text) {
        if (playerId == Security::SecurityModule::kConsole) {
            Framework::Logging::GetLogger("Chat")->info("To the console: {}", text);
            return;
        }
        auto *net         = _server.GetNetworkingEngine()->GetNetworkServer();
        auto *replication = Replication(_server);
        if (!net || !replication) {
            return;
        }
        MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
        if (const auto player = replication->GetWorld().Read<Shared::Entities::PlayerEntity>(playerId)) {
            owner = player->ownerGUID;
        }
        if (owner == MafiaNet::UNASSIGNED_PEER_GUID) {
            return;
        }
        Framework::Networking::RPC::ChatMessage message;
        message.author = "Server";
        message.text   = text;
        net->SendRPC(message, MafiaNet::ToGuid(owner));
    }

    void CommandsModule::RunTestCommands() {
        const std::vector<std::string> commands = _api.TakeTestCommands();
        for (const auto &line : commands) {
            std::istringstream in(line);
            std::string word;
            in >> word;
            std::vector<std::string> args;
            for (std::string arg; in >> arg;) {
                args.push_back(arg);
            }
            if (word == "bot" || word == "rec") {
                HandleCommand(_bot.AnchorId(), word, args, true);
            }
            else if (word == "items") {
                _bot.SetItems(args);
            }
            else if (word == "unprop") {
                _world.RemoveTestProps();
            }
            else if (word == "prop" && !args.empty()) {
                auto *replication = Replication(_server);
                std::optional<PlayerSnapshot> anchor;
                if (replication) {
                    if (const auto player = replication->GetWorld().Read<Shared::Entities::PlayerEntity>(_bot.AnchorId())) {
                        anchor = Snapshot(*player);
                    }
                }
                if (!anchor) {
                    Framework::Logging::GetLogger("AvatarMP")->warn("test: prop: no anchor player");
                    continue;
                }
                const glm::quat &q  = anchor->rotation;
                const float heading = std::atan2(2.0f * (q.w * q.y + q.x * q.z), 1.0f - 2.0f * (q.x * q.x + q.y * q.y));
                const float at[3] {anchor->position.x + 3.0f * std::sin(heading), anchor->position.y, anchor->position.z + 3.0f * std::cos(heading)};
                _world.AddTestProp(args[0], at, heading);
            }
            // tp <x> <y> <z> [heading]: the anchor player teleported there by their game (a recording
            // replayed where it was made, on its own terrain, rather than moved beside them).
            else if (word == "tp" && args.size() >= 3) {
                auto *net         = _server.GetNetworkingEngine()->GetNetworkServer();
                auto *replication = Replication(_server);
                if (!net || !replication) {
                    continue;
                }
                std::optional<PlayerSnapshot> anchor;
                if (const auto player = replication->GetWorld().Read<Shared::Entities::PlayerEntity>(_bot.AnchorId())) {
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
                _server.GetSecurity().GrantTeleport(anchor->id, 5.0);
                net->SendRPC(action, MafiaNet::ToGuid(anchor->owner));
            }
            Framework::Logging::GetLogger("AvatarMP")->info("test: {}", line);
        }
    }

    void CommandsModule::HandleCommand(uint64_t senderNetworkId, const std::string &command, const std::vector<std::string> &args, bool trusted) {
        auto &security   = _server.GetSecurity();
        const bool admin = trusted || security.IsAdmin(senderNetworkId);
        const auto refuse = [&]() {
            Tell(senderNetworkId, fmt::format("You are not allowed to use /{}.", command));
            Framework::Logging::GetLogger("AvatarMP")->info("/{} refused to player {} (account {}): not in server.json \"admins\"", command, senderNetworkId, security.AccountOf(senderNetworkId));
        };
        // /tp <name> (yourself to them), /tp <who> <name>, /heal [name], /revive [name]: done to a
        // player's own character by their game. /tp and anyone else's /heal or /revive: admins;
        // their own /heal or /revive: admins, or everyone with server.json "player_heal".
        if (command == "tp" || command == "heal" || command == "revive") {
            auto *net         = _server.GetNetworkingEngine()->GetNetworkServer();
            auto *replication = Replication(_server);
            if (!net || !replication) {
                return;
            }
            const auto lower = [](std::string text) {
                std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
                return text;
            };
            std::optional<PlayerSnapshot> sender;
            std::vector<PlayerSnapshot> players;
            replication->GetWorld().ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
                players.push_back(Snapshot(*player));
                if (player.Id() == senderNetworkId) {
                    sender = players.back();
                }
            });
            // A name, or its start.
            const auto find = [&](const std::string &name) -> std::optional<PlayerSnapshot> {
                const std::string wanted = lower(name);
                for (const auto &player : players) {
                    if (lower(player.nickname).rfind(wanted, 0) == 0) {
                        return player;
                    }
                }
                return std::nullopt;
            };
            std::optional<PlayerSnapshot> first, second;
            for (size_t i = 0; i < args.size() && i < 2; ++i) {
                auto &slot = i == 0 ? first : second;
                slot       = find(args[i]);
                if (!slot) {
                    Tell(senderNetworkId, fmt::format("No player named {}.", args[i]));
                    return;
                }
            }
            const std::string by = sender ? sender->nickname : std::string("Server");
            const auto headingOf = [](const glm::quat &q) {
                return std::atan2(2.0f * (q.w * q.y + q.x * q.z), 1.0f - 2.0f * (q.x * q.x + q.y * q.y));
            };
            Shared::RPC::PlayerAction action;
            std::optional<PlayerSnapshot> target;
            if (command == "tp") {
                if (!admin) {
                    refuse();
                    return;
                }
                // The one who moves, and to whom.
                std::optional<PlayerSnapshot> mover = second ? first : sender;
                const std::optional<PlayerSnapshot> &to = second ? second : first;
                if (!mover || !to || mover->id == to->id) {
                    Tell(senderNetworkId, "/tp <name>: you to that player; /tp <who> <name>: one player to another.");
                    return;
                }
                target      = mover;
                action.kind = Shared::RPC::PlayerAction::Teleport;
                // A step behind them.
                const float heading = headingOf(to->rotation);
                action.position[0]  = to->position.x - 2.0f * std::sin(heading);
                action.position[1]  = to->position.y;
                action.position[2]  = to->position.z - 2.0f * std::cos(heading);
                action.heading      = heading;
                Say(mover->id == (sender ? sender->id : 0) ? fmt::format("{} goes to {}.", by, to->nickname) : fmt::format("{} sends {} to {}.", by, mover->nickname, to->nickname));
            }
            else {
                target = first ? first : sender;
                if (!target) {
                    Tell(senderNetworkId, fmt::format("/{} <name>", command));
                    return;
                }
                const bool self = sender && target->id == sender->id;
                if (!admin && !(self && _server.GetModConfig().Get<bool>("player_heal"))) {
                    refuse();
                    return;
                }
                action.kind        = command == "heal" ? Shared::RPC::PlayerAction::Heal : Shared::RPC::PlayerAction::Revive;
                action.position[0] = target->position.x;
                action.position[1] = target->position.y;
                action.position[2] = target->position.z;
                action.heading     = headingOf(target->rotation);
                Say(fmt::format("{} {} {}.", by, command == "heal" ? "heals" : "revives", target->nickname));
            }
            // The bot has no game: its health is kept here.
            if (target->id == _bot.Id()) {
                if (command != "tp") {
                    _bot.RestoreHealth(target->maxHealth);
                }
                return;
            }
            // The move or the health it makes is the server's (features/security).
            if (command == "tp" || command == "revive") {
                security.GrantTeleport(target->id, 5.0);
            }
            if (command != "tp") {
                security.GrantHeal(target->id, 5.0);
                // The server's health of them is full again (docs/design/health.md).
                if (auto entity = replication->GetWorld().Write<Shared::Entities::PlayerEntity>(target->id)) {
                    if (auto *player = dynamic_cast<Security::ServerPlayer *>(&*entity)) {
                        player->HealByServer(-1.0f);
                    }
                }
            }
            net->SendRPC(action, MafiaNet::ToGuid(target->owner));
            return;
        }
        // Admins only: /setspawn [off], /time <hour>|off, /weather, /population (features/rules),
        // /rec (features/recording), /bot.
        const bool known = command == "setspawn" || command == "time" || command == "weather" || command == "population" || command == "rec" || command == "bot";
        if (!known) {
            Tell(senderNetworkId, fmt::format("Unknown command /{}", command));
            return;
        }
        if (!admin) {
            refuse();
            return;
        }
        if (command == "setspawn") {
            _rules.HandleSetSpawn(senderNetworkId, args);
        }
        else if (command == "time") {
            _rules.HandleTime(args);
        }
        else if (command == "weather") {
            _rules.HandleWeather(args);
        }
        else if (command == "population") {
            _rules.HandlePopulation(args);
        }
        // /rec list | play <file|latest> [nickname] [loop] [here] | stop | split.
        else if (command == "rec") {
            _recording.HandleCommand(senderNetworkId, args);
        }
        else {
            _bot.HandleCommand(args);
        }
    }
} // namespace AvatarMP::Features::Commands
