#pragma once

#include <atomic>

namespace AvatarMP::Game {
    // Switches in the F8 window, to tell which remote-player feature misbehaves.
    inline std::atomic_bool gToggleWeapons {true};
    inline std::atomic_bool gToggleRiding {true};
    inline std::atomic_bool gToggleLooks {true};    // body (gender, face) and outfit pieces
    inline std::atomic_bool gToggleFeatures {true}; // hair, tattoos... (items)
    inline std::atomic_bool gToggleGear {true};     // gear pieces (items)
} // namespace AvatarMP::Game
