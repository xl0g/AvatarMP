#pragma once

namespace AvatarMP {
    class Server;
}

namespace AvatarMP::Features::Bot {
    class BotModule;
}

namespace AvatarMP::Features::Recording {
    class RecordingService;
}

namespace AvatarMP::Features::Combat {
    // Gun shots and arrows relayed to everyone else, and PvP damage forwarded to the victim's game.
    // The shooter's game saw the hit, the victim's game applies it; the server only refuses what is
    // impossible (pvp off, dead players, out of range, too much, too often).
    //
    // Threads: the handlers run on the packet thread and keep no state; what the bot needs (the
    // anchor's shots, a hit on the bot) is posted to the tick thread.
    class CombatModule final {
      public:
        CombatModule(Server &server, Bot::BotModule &bot, Recording::RecordingService &recording);

        CombatModule(const CombatModule &)            = delete;
        CombatModule &operator=(const CombatModule &) = delete;

        void RegisterRpcs();

      private:
        Server &_server;
        Bot::BotModule &_bot;
        Recording::RecordingService &_recording;
    };
} // namespace AvatarMP::Features::Combat
