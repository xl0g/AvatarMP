#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace AvatarMP::Game {
    // The game runs its own Rogue server in the process, on a thread of its own: NPCs exist there
    // (docs/re/spawn.md). Installs a hook on that thread's tick (WorldOwner::Tick).
    bool InitServerWorld();

    struct RemotePlayerPose {
        uint64_t playerId = 0;
        float position[3] {};
        float heading = 0.0f;
    };

    // The other players as the client last heard of them. Each gets a character on the game's
    // server, moved to its pose every server tick, and removed once it is no longer listed.
    void SetRemotePlayers(std::vector<RemotePlayerPose> poses);

    // Remote characters placed exactly at the player's pose every tick (no walk animation), or
    // walked there with move orders (the default).
    void SetExactPlacement(bool exact);

    // The NPC config remote players' characters (and the F10 test) are spawned from.
    void SetNpcConfig(const std::string &name);

    // Test: on the next server tick, spawns a navi_fake_player at a position, or despawns it.
    void RequestTestSpawn(const float position[3], float heading);
    void RequestTestDespawn();

    // The NPC config name of an agent (a client or server entity), or false.
    bool ReadAgentConfigName(uintptr_t agent, char *name, size_t size);
} // namespace AvatarMP::Game
