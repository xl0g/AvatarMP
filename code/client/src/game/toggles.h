#pragma once

#include <atomic>

namespace AvatarMP::Game {
    // Switches in the F8 window, to tell which remote-player feature misbehaves.
    inline std::atomic_bool gRemoteWeapons {true};
    inline std::atomic_bool gRemoteRiding {true};
    inline std::atomic_bool gRemoteLooks {true};
} // namespace AvatarMP::Game
