#pragma once

#include <networking/replication/world.h>

#include <cstdint>
#include <string>
#include <vector>

namespace AvatarMP {
    class Server;
}

namespace AvatarMP::Features::Api {
    class ApiModule;
}

namespace AvatarMP::Features::Bot {
    class BotModule;
}

namespace AvatarMP::Features::Recording {
    class RecordingService;
}

namespace AvatarMP::Features::Rules {
    class RulesModule;
}

namespace AvatarMP::Features::World {
    class WorldModule;
}

namespace AvatarMP::Features::Commands {
    // The chat: lines relayed to everyone, "/" commands and the test endpoint's lines dispatched to
    // the feature that owns what they change, and the server's own lines (Say).
    //
    // Threads: OnChatMessage and OnChatCommand run on the packet thread (each within the sender's
    // budget, features/security); OnConsoleCommand on the console's; a command is posted to the
    // tick thread, where every feature it reaches keeps its state. RunTestCommands runs on the tick
    // thread. Say may be called from either (it only broadcasts).
    class CommandsModule final {
      public:
        CommandsModule(Server &server, Api::ApiModule &api, Bot::BotModule &bot, Rules::RulesModule &rules, Recording::RecordingService &recording, World::WorldModule &world);

        CommandsModule(const CommandsModule &)            = delete;
        CommandsModule &operator=(const CommandsModule &) = delete;

        void Say(const std::string &text);

        void OnChatMessage(uint64_t senderNetworkId, const std::string &text, Framework::Networking::Replication::World &world);
        void OnChatCommand(uint64_t senderNetworkId, const std::string &command, const std::vector<std::string> &args);
        // A server console line ("time 12", "/tp a b"): a command with every right.
        void OnConsoleCommand(const std::string &command, const std::vector<std::string> &args);

        // Tick thread: the lines POST /avatarmp/test queued since the last update.
        //   "bot <args>", "rec <args>" as /bot and /rec from the anchor player; "items <32 hex> ..."
        //   the bot wears these items; "tp <x> <y> <z> [heading]" the anchor player teleported;
        //   "prop <name>" a server prop 3 m in front of the anchor player (not saved), "unprop" those
        //   removed.
        void RunTestCommands();

      private:
        // A chat command (or a test "bot"/"rec" line, or a console line: trusted), on the tick thread.
        // Permissions by account: server.json "admins" (features/security).
        void HandleCommand(uint64_t senderNetworkId, const std::string &command, const std::vector<std::string> &args, bool trusted);
        // A line to one player only (the console: the log).
        void Tell(uint64_t playerId, const std::string &text);

        Server &_server;
        Api::ApiModule &_api;
        Bot::BotModule &_bot;
        Rules::RulesModule &_rules;
        Recording::RecordingService &_recording;
        World::WorldModule &_world;
    };
} // namespace AvatarMP::Features::Commands
