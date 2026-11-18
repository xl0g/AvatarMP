#pragma once

#include <atomic>

namespace AvatarMP::Game {
    // Switches in the F8 window, to tell which remote-player feature misbehaves.
    inline std::atomic_bool gToggleWeapons {true};
    inline std::atomic_bool gToggleRiding {false}; // client riding pose for remote riders (test)
    inline std::atomic_bool gToggleLooks {true};    // body (gender, face) and outfit pieces
    // Off by default: dressing a remote replica from outside (visual overrides re-done while the
    // game re-dresses it) crashed the game (2026-11-17).
    inline std::atomic_bool gToggleFeatures {false}; // hair, tattoos... (items)
    inline std::atomic_bool gToggleGear {false};     // gear pieces (items)
    // Remote riders seated by the game's server riding context (docs/re/mounts_v2.md). Off: the mount
    // floated in the void, the rider was not shown, and a later respawn crashed (2026-11-18).
    inline std::atomic_bool gToggleNativeRiding {false};
} // namespace AvatarMP::Game
