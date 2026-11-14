#pragma once

#include <cstddef>
#include <cstdint>

namespace AvatarMP::Game {
    // The game runs its own Rogue server in the process, on a thread of its own: NPCs exist there
    // (docs/re/spawn.md). Installs a hook on that thread's tick (WorldOwner::Tick).
    bool InitServerWorld();

    // Test: on the next server tick, spawns a navi_fake_player at a position, or despawns it.
    void RequestTestSpawn(const float position[3], float heading);
    void RequestTestDespawn();

    // The NPC config name of an agent (a client or server entity), or false.
    bool ReadAgentConfigName(uintptr_t agent, char *name, size_t size);
} // namespace AvatarMP::Game
