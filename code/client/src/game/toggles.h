#pragma once

#include <atomic>

namespace AvatarMP::Game {
    // Switches in the F8 window, to tell which remote-player feature misbehaves.
    inline std::atomic_bool gToggleWeapons {true};
    inline std::atomic_bool gToggleRiding {true};
    inline std::atomic_bool gToggleLooks {true};
} // namespace AvatarMP::Game
