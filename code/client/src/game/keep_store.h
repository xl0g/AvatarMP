#pragma once

#include <cstdint>

namespace AvatarMP::Game::Keep {
    // Values the game module learns once (from a hook on something the game does once, like building
    // its world) and must not lose when it is reloaded (core/game_module.h). Kept in a block on the
    // process heap that the next module finds again through an environment variable of the process;
    // nothing of the core is involved. Validate what you read: the game may have changed since.
    enum class Slot : uint32_t {
        SpawnManager,      // server_world.cpp: the last spawn manager built
        SpawnManagerWorld, // and its world
        PropOwner,         // server_world.cpp: the owner our props are spawned under (process heap)
        HumanGroup0,       // server_world.cpp: the spawn group of the human we play as (removed by
        HumanGroup1,       // the next module if this one is reloaded meanwhile)
        ColorOriginals,    // customization.cpp: the game's colours of the item types we changed (process heap)
        MapBlips,          // map_blips.cpp: our map references, removed by the next module (process heap)
        HumanParts,        // human_look.cpp: the parts of the human we play, made again by the next module (process heap text)
        Count
    };
    uint64_t Get(Slot slot);
    void Set(Slot slot, uint64_t value);
} // namespace AvatarMP::Game::Keep
