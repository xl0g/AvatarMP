#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>

namespace AvatarMP::Features::World {
    // The server's NPCs (Shared::Entities::WorldNpcEntity, docs/design/world_sync.md) spawned on our
    // game's server while they are streamed to us, removed when they leave. The state is here, in
    // the core: a reload of the game module (core/game_module.h) does not forget what was spawned.
    class WorldService final {
      public:
        // Main thread, every frame: the WorldNpc entities streamed to us now.
        void Sync();
        // The game's server thread, every tick: at most one spawn and the despawns due.
        void Update(uintptr_t worldOwner);

      private:
        struct Wanted {
            std::string config;
            float position[3] {};
            float heading = 0.0f;
        };
        struct Spawned {
            uint64_t group[2] {};
            bool failed       = false;
            uint64_t failedAt = 0; // tried again 5 s after a failure
        };
        std::mutex _mutex;
        std::map<uint64_t, Wanted> _wanted; // by entity id, under _mutex
        std::map<uint64_t, Spawned> _spawned; // server thread only
    };
} // namespace AvatarMP::Features::World
