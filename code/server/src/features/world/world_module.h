#pragma once

#include <cstdint>
#include <vector>

namespace AvatarMP {
    class Server;
}

namespace AvatarMP::Features::World {
    // The world's population as the server's admin decides it (docs/design/world_sync.md):
    // server.json "world_population" ("native": each game peoples its world; "server": only the
    // server's NPCs) goes to the players with the game rules (RulesModule); "world_npcs" are put in
    // the world as WorldNpc entities, which every client within range spawns on its game's server.
    class WorldModule final {
      public:
        explicit WorldModule(Server &server);

        WorldModule(const WorldModule &)            = delete;
        WorldModule &operator=(const WorldModule &) = delete;

        // Tick thread: the configured NPCs made once the replication world is up.
        void Update();

      private:
        Server &_server;
        bool _made = false;
        std::vector<uint64_t> _npcs; // their entity ids
    };
} // namespace AvatarMP::Features::World
