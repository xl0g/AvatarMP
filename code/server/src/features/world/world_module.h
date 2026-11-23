#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>

namespace AvatarMP {
    class Server;
}

namespace AvatarMP::Features::World {
    // The world's population as the server's admin decides it (docs/design/world_sync.md):
    // server.json "world_population" ("native": each game peoples its world; "server": only the
    // server's NPCs) goes to the players with the game rules (RulesModule). The server's NPCs are
    // WorldNpc entities, which every client within range spawns on its game's server: those of
    // server.json "world_npcs" and those of world.json (beside the server), which the in-game editor
    // (Shared::RPC::WorldEdit, from players in "editors") adds to, moves and removes from.
    class WorldModule final {
      public:
        explicit WorldModule(Server &server);

        WorldModule(const WorldModule &)            = delete;
        WorldModule &operator=(const WorldModule &) = delete;

        // Tick thread: the NPCs made once the replication world is up.
        void Update();

      private:
        struct Npc {
            std::string config;
            float position[3] {};
            float heading = 0.0f;
            bool saved    = false; // from world.json or the editor: written back to world.json
        };
        uint64_t Make(const Npc &npc);
        void Save();

        Server &_server;
        bool _made = false;
        std::mutex _mutex;
        std::map<uint64_t, Npc> _npcs; // by entity id
    };
} // namespace AvatarMP::Features::World
