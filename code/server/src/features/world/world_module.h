#pragma once

#include <chrono>
#include <functional>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>

#include <mafianet/types.h>

#include "shared/features/world/world_prop_entity.h"

namespace AvatarMP {
    class Server;
}

namespace AvatarMP::Shared::RPC {
    struct WorldEdit;
}

namespace AvatarMP::Features::World {
    // The world's population as the server's admin decides it (docs/design/world_sync.md):
    // server.json "world_population" ("native": each game peoples its world; "server": only the
    // server's NPCs) goes to the players with the game rules (RulesModule). The server's NPCs are
    // WorldNpc entities, which every client within range spawns on its game's server: those of
    // server.json "world_npcs" and those of world.json (beside the server), which the in-game editor
    // (Shared::RPC::WorldEdit, from the accounts in "admins" and "editors") adds to, moves and removes from. Its props
    // are WorldProp entities, the same way ("world_props", world.json "props").
    class WorldModule final {
      public:
        explicit WorldModule(Server &server);

        WorldModule(const WorldModule &)            = delete;
        WorldModule &operator=(const WorldModule &) = delete;

        // Tick thread: the NPCs made once the replication world is up.
        void Update();
        // A player joined: the world's entity states as the players changed them, when server.json
        // "share_entity_states" is on (at most one RPC's worth).
        void OnPlayerConnect(MafiaNet::PeerGuid guid);

        // Tick thread, for the tests (POST /avatarmp/test "prop <name>", "unprop"): a prop that is
        // not saved to world.json, at that place; all of them removed.
        uint64_t AddTestProp(const std::string &name, const float position[3], float heading);
        void RemoveTestProps();

        // Tick thread, for the resources' scripts (World.spawnNpc, core/script_world.h): an NPC that is not saved
        // to world.json, simulated by the nearest player like every server NPC; respawned after death only when
        // asked. Its entity id (0 if the world is not up).
        uint64_t SpawnScripted(const std::string &config, const float position[3], float heading, bool respawn);
        // A scripted NPC removed (false: not one of them).
        bool RemoveScripted(uint64_t id);
        // Tick thread, for the resources' scripts (World.spawnProp, features/scripting/script_api.h): a prop
        // that is not saved to world.json nor removed by the tests' "unprop". Its entity id (0 if the world
        // is not up). Moved: spawned again there by every client (a new revision), not slid.
        uint64_t SpawnScriptedProp(const std::string &name, const float position[3], float heading, float scale);
        bool RemoveScriptedProp(uint64_t id);
        bool MoveScriptedProp(uint64_t id, const float position[3], float heading);
        // Tick thread, World.attachProp/detachProp: the prop carried by a player (each client places it on the
        // carrier's bone), or put down at that place (attach.target 0). Both a new revision. Follow keeps a
        // carried prop's entity on its carrier, for streaming (no revision: the clients place it themselves).
        bool AttachScriptedProp(uint64_t id, const Shared::Entities::PropAttachment &attach);
        bool DetachScriptedProp(uint64_t id, const float position[3], float heading);
        bool FollowScriptedProp(uint64_t id, const float position[3]);
        // Tick thread: called once each time a server NPC dies (its entity id).
        std::function<void(uint64_t)> onNpcDied;

      private:
        struct Npc {
            std::string config;
            float position[3] {};
            float heading = 0.0f;
            bool saved    = false; // from world.json or the editor: written back to world.json
            bool scripted = false; // made by a resource's script
            bool respawn  = true;
        };
        struct Prop {
            std::string name;
            float position[3] {};
            float heading = 0.0f;
            float scale   = 1.0f;
            float rotation[4] {0.0f, 0.0f, 0.0f, 1.0f}; // quaternion x, y, z, w (heading: its yaw)
            bool saved    = false; // from world.json or the editor: written back to world.json
            bool scripted = false; // made by a resource's script
        };
        bool ShareEntityStates();
        size_t SavedCount() const; // under _mutex
        uint64_t Make(const Npc &npc);
        uint64_t Make(const Prop &prop);
        void ApplyPropEdit(const Shared::RPC::WorldEdit &edit, float scale, const std::string &nickname);
        void RespawnDead();
        void Save();

        Server &_server;
        bool _made = false;
        std::mutex _mutex;
        std::map<uint64_t, Npc> _npcs; // by entity id
        std::map<uint64_t, Prop> _props; // by entity id
        std::map<uint64_t, std::chrono::steady_clock::time_point> _diedAt;
        std::map<std::pair<uint32_t, int32_t>, uint8_t> _entityStates; // (uid, bit) -> on, under _mutex
        std::chrono::steady_clock::time_point _checkedAt {};
    };
} // namespace AvatarMP::Features::World
