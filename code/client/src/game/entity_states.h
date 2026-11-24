#pragma once

#include <cstdint>
#include <vector>

namespace AvatarMP::Game {
    // The world's entity states (docs/re/world.md 4): a 32-bit flag mask per entity uid, which the
    // game's server keeps for its plants, crates, doors and the like, and replicates to its client.
    // Every change our game makes is recorded (EntityStates::SetBit hooked) and sent; the server
    // keeps them and every other game replays them (docs/design/world_sync.md, step 4).
    struct EntityStateChange {
        uint32_t uid = 0;
        int32_t bit  = 0;
        uint8_t on   = 0;
    };
    bool InitEntityStates();
    // Main thread: our game's changes since the last call, to send.
    std::vector<EntityStateChange> TakeEntityStateChanges();
    // Any thread: changes from other players, applied on the game's server at its next tick.
    void QueueEntityStateChanges(const std::vector<EntityStateChange> &changes);
    // Game's server thread, every tick.
    void ApplyEntityStateChanges(uintptr_t world);
} // namespace AvatarMP::Game
