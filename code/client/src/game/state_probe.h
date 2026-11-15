#pragma once

#include <cstdint>

namespace AvatarMP::Game {
    // Test: traces the local player's movement-state variables (docs/re/player_state.md section 1)
    // whenever one changes, to tie jumps, climbs and crouching to values. Called once a frame.
    void ProbeLocalPlayerState(uintptr_t entity);
} // namespace AvatarMP::Game
