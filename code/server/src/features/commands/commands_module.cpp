#include "commands_module.h"

#include "core/module_support.h"
#include "core/server.h"
#include "features/api/api_module.h"
#include "features/bot/bot_module.h"
#include "features/player/player_snapshot.h"
#include "features/recording/recording_service.h"
#include "features/rules/rules_module.h"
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
        // Every line goes to everyone, under its author's nickname.
        auto *net = _server.GetNetworkingEngine()->GetNetworkServer();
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

    void CommandsModule::OnChatCommand(uint64_t senderNetworkId, const std::string &command, const std::vector<std::string> &args) {
        // The commands work on the bot's and the session's state, which the tick thread keeps.
        _server.PostToTick([this, senderNetworkId, command, args]() {
            HandleCommand(senderNetworkId, command, args);
        });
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
                HandleCommand(_bot.AnchorId(), word, args);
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
                net->SendRPC(action, MafiaNet::ToGuid(anchor->owner));
            }
            Framework::Logging::GetLogger("AvatarMP")->info("test: {}", line);
        }
    }

    void CommandsModule::HandleCommand(uint64_t senderNetworkId, const std::string &command, const std::vector<std::string> &args) {
        // /tp <name>, /heal [name], /revive <name>: done to a player's own character by their game.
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
            if (target->id == _bot.Id()) {
                _bot.RestoreHealth(target->maxHealth);
                return;
            }
            net->SendRPC(action, MafiaNet::ToGuid(target->owner));
            return;
        }
        // /setspawn [off], /time <hour>|off (features/rules).
        if (command == "setspawn") {
            _rules.HandleSetSpawn(senderNetworkId, args);
            return;
        }
        if (command == "time") {
            _rules.HandleTime(args);
            return;
        }
        if (command == "weather") {
            _rules.HandleWeather(args);
            return;
        }
        // /rec list | play <file|latest> [nickname] [loop] [here] | stop | split (features/recording).
        if (command == "rec") {
            _recording.HandleCommand(senderNetworkId, args);
            return;
        }
        if (command != "bot") {
            Say(fmt::format("Unknown command /{}", command));
            return;
        }
        _bot.HandleCommand(args);
    }
} // namespace AvatarMP::Features::Commands
