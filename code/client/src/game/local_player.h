#pragma once

#include <cstdint>

namespace AvatarMP::Game {
    struct LocalPlayerState {
        uintptr_t entity = 0;
        float position[3] {};
        float heading = 0.0f; // radians
    };

    // Finds the game's client module global. False when the pattern is not found (another build).
    bool InitLocalPlayer();

    // Reads the local player entity through the chain RClient_Module -> client -> world ->
    // local player info -> handle -> entity (docs/re/player.md). False in menus and loading screens,
    // where a link is missing. Reads are guarded: a stale pointer gives false rather than a crash.
    bool ReadLocalPlayer(LocalPlayerState &state);
} // namespace AvatarMP::Game
