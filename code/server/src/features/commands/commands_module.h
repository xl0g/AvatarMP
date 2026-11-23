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

namespace AvatarMP::Features::Commands {
    // The chat: lines relayed to everyone, "/" commands and the test endpoint's lines dispatched to
    // the feature that owns what they change, and the server's own lines (Say).
    //
    // Threads: OnChatMessage and OnChatCommand run on the packet thread; a command is posted to the
    // tick thread, where every feature it reaches keeps its state. RunTestCommands runs on the tick
    // thread. Say may be called from either (it only broadcasts).
    class CommandsModule final {
      public:
        CommandsModule(Server &server, Api::ApiModule &api, Bot::BotModule &bot, Rules::RulesModule &rules, Recording::RecordingService &recording);

        CommandsModule(const CommandsModule &)            = delete;
        CommandsModule &operator=(const CommandsModule &) = delete;

        void Say(const std::string &text);

        void OnChatMessage(uint64_t senderNetworkId, const std::string &text, Framework::Networking::Replication::World &world);
        void OnChatCommand(uint64_t senderNetworkId, const std::string &command, const std::vector<std::string> &args);

        // Tick thread: the lines POST /avatarmp/test queued since the last update.
        //   "bot <args>", "rec <args>" as /bot and /rec from the anchor player; "items <32 hex> ..."
        //   the bot wears these items; "tp <x> <y> <z> [heading]" the anchor player teleported.
        void RunTestCommands();

      private:
        // A chat command (or a test "bot"/"rec" line), on the tick thread.
        void HandleCommand(uint64_t senderNetworkId, const std::string &command, const std::vector<std::string> &args);

        Server &_server;
        Api::ApiModule &_api;
        Bot::BotModule &_bot;
        Rules::RulesModule &_rules;
        Recording::RecordingService &_recording;
    };
} // namespace AvatarMP::Features::Commands
