#pragma once

#include "game/server_world.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace AvatarMP::Features::World {
    // The server's NPCs (Shared::Entities::WorldNpcEntity, docs/design/world_sync.md) spawned on our
    // game's server while they are streamed to us, removed when they leave. The one we simulate (the
    // Framework elected us) runs on its own and we send its pose; the others are driven to the pose
    // their simulator sends. The state is here, in the core: a reload of the game module
    // (core/game_module.h) does not forget what was spawned.
    class WorldService final {
      public:
        // Main thread, every frame: the WorldNpc entities streamed to us now, and the poses of those
        // we simulate written into them.
        void Sync();
        // The game's server thread, every tick: at most one spawn, the despawns due, our NPCs' poses
        // read, the others driven.
        void Update(uintptr_t worldOwner);

        // Any thread: the server's NPCs streamed to us now (the world editor's list).
        struct Seen {
            uint64_t id = 0;
            std::string config;
            float position[3] {};
            float heading   = 0.0f;
            bool simulating = false;
        };
        std::vector<Seen> Streamed();
        // Any thread: the server's props streamed to us now (the world editor's list).
        struct SeenProp {
            uint64_t id = 0;
            std::string name;
            float position[3] {};
            float heading = 0.0f;
            float scale   = 1.0f;
            bool spawned  = false; // in our game now
        };
        std::vector<SeenProp> StreamedProps();

        // Damage to a server NPC: from the server, to one we simulate (any thread); and the damage
        // our copies of others' took, to send (main thread).
        void QueueDamage(uint64_t npcId, float amount);
        std::vector<std::pair<uint64_t, float>> TakeDamageDealt();

      private:
        struct Wanted {
            std::string config;
            uint16_t revision = 0;
            Game::NpcPose pose;
            float health    = -1.0f;
            bool simulating = false;
        };
        struct Report {
            Game::NpcPose pose;
            float health      = -1.0f;
            uint16_t revision = 0; // of the NPC it was read from: an older one is not sent
        };
        struct Spawned {
            uint64_t group[2] {};
            uintptr_t record  = 0;
            uint16_t revision = 0; // placed anew by the server: spawned again
            bool failed       = false;
            uint64_t failedAt = 0; // tried again 5 s after a failure
            bool simulating   = false;
            // Ours: the last pose read, for its velocity.
            float last[3] {};
            double lastAt = 0.0;
            float velocity[2] {};
            // Not ours: died here while alive for its simulator (the kill sent), when.
            uint64_t diedAt = 0;
        };
        // The server's props (Shared::Entities::WorldPropEntity): made in our game while streamed.
        struct WantedProp {
            std::string name;
            float position[3] {};
            float heading     = 0.0f;
            float scale       = 1.0f;
            uint16_t revision = 0;
        };
        struct SpawnedProp {
            uint64_t uid[2] {};    // the game's prop uid; 0: not made (refused)
            uint16_t revision = 0; // placed anew by the server: made again
            uint64_t triedAt  = 0; // tried again 5 s after a refusal
            uint64_t seenAt   = 0; // first wanted, for the world.prop check
        };
        void UpdateProps();

        std::mutex _mutex;
        std::map<uint64_t, Wanted> _wanted;          // by entity id, under _mutex
        std::map<uint64_t, WantedProp> _wantedProps; // by entity id, under _mutex
        std::map<uint64_t, SpawnedProp> _spawnedProps; // server thread only
        std::map<uint64_t, bool> _propsIn;           // id -> made in our game, under _mutex (the editor's)
        uint64_t _propsCheckedAt = 0;                // server thread only
        std::map<uint64_t, Report> _reported; // the state of those we simulate, under _mutex
        std::map<uint64_t, float> _damageIn;  // under _mutex
        std::vector<std::pair<uint64_t, float>> _damageOut; // under _mutex
        std::map<uint64_t, Spawned> _spawned;        // server thread only
    };
} // namespace AvatarMP::Features::World
