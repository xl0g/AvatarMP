#pragma once

#include "core/module_support.h"

#include "features/persistence/player_store.h"
#include "shared/features/player/player_entity.h"

#include <integrations/server/instance.h>
#include <networking/replication/world.h>

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace AvatarMP {
    class Server;
}

namespace AvatarMP::Features::Bot {
    class BotModule;
}

namespace AvatarMP::Features::Recording {
    class RecordingService;
}

namespace AvatarMP::Features::Player {
    // Each connection's avatar, its look kept by nickname, its animation variables relayed to everyone
    // else, and what the server tells about who is playing (the log, the launcher's server list).
    //
    // Threads: OnPlayerConnect, OnPlayerDisconnect and the RPC handlers run on the packet thread;
    // LogPositions and UpdateInfo on the tick thread. The looks and the player list are behind their
    // own mutexes; what the bot needs of a relay is posted to the tick thread.
    class PlayerModule final {
      public:
        PlayerModule(Server &server, Bot::BotModule &bot, Recording::RecordingService &recording);

        PlayerModule(const PlayerModule &)            = delete;
        PlayerModule &operator=(const PlayerModule &) = delete;

        // Before anyone connects: how far players stream.
        void ConfigureStreaming();
        void RegisterRpcs();

        void OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &info, Framework::Networking::Replication::World &world);
        void OnPlayerDisconnect(MafiaNet::PeerGuid guid, Framework::Networking::Replication::World &world);

        // Tick thread, each on its own period.
        void LogPositions();
        void UpdateInfo();

        // Any thread: the real players' nicknames, as of the last UpdateInfo.
        std::vector<std::string> PlayersOnline() const;

      private:
        Server &_server;
        Bot::BotModule &_bot;
        Recording::RecordingService &_recording;

        // players.db: each account's look and position between sessions (Persistence::PlayerStore).
        Persistence::PlayerStore _store;
        std::mutex _accountsMutex;
        std::map<MafiaNet::PeerGuid, std::string> _accounts; // connection -> its proven account id
        std::string AccountOf(MafiaNet::PeerGuid guid);
        double _lastPositionsSave = 0.0;

        // Players' looks, by nickname, kept while the server runs (packet thread: SetLook, connects).
        std::mutex _looksMutex;
        std::map<std::string, Shared::Entities::PlayerLook> _looks;

        double _lastPositionsLog = 0.0;
        // For the launcher's server list (GET /avatarmp on the HTTP API port): who is playing,
        // refreshed on the server's thread.
        double _lastInfo = 0.0;
        mutable std::mutex _infoMutex;
        std::vector<std::string> _infoPlayers;
    };
} // namespace AvatarMP::Features::Player
