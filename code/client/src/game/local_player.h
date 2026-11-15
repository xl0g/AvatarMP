#pragma once

#include <cstdint>

namespace AvatarMP::Game {
    struct LocalPlayerState {
        uintptr_t entity = 0;
        float position[3] {};
        float heading = 0.0f; // radians
    };

    // The local player's movement state (docs/re/player_state.md section 1, values measured in game).
    struct MovementState {
        bool crouched     = false;
        int airType       = 0; // 0 ground, 1 air, 5 take-off
        int traversal     = 0; // 0 none, 1 step up, 2 vault/climb
        int jumpCount     = 0; // grows by one per jump
        float jumpHeight  = 0.0f; // of the last jump: about 1.2 m, 3.3 m charged
    };
    bool ReadMovementState(uintptr_t entity, MovementState &state);

    // Finds the game's client module global. False when the pattern is not found (another build).
    bool InitLocalPlayer();

    // Reads the local player entity through the chain RClient_Module -> client -> world ->
    // local player info -> handle -> entity (docs/re/player.md). False in menus and loading screens,
    // where a link is missing. Reads are guarded: a stale pointer gives false rather than a crash.
    bool ReadLocalPlayer(LocalPlayerState &state);
} // namespace AvatarMP::Game
