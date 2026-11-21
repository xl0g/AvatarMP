#pragma once

#include <atomic>

namespace AvatarMP::Core::TestSwitches {
    // A/B switches for test sessions (scripts/test_session.sh), read once a second from
    // AvatarMP/switches.txt ("<name> 0|1" per line) without restarting the game. Absent: on.
    inline std::atomic_bool gMountAnimCopy {true}; // the sender's mount animation variables onto a native rider's mount replica
    inline std::atomic_bool gRiderAnimCopy {true}; // the sender's animation variables onto a rider's replica while it rides

    // Main thread, every frame.
    void Poll();
} // namespace AvatarMP::Core::TestSwitches
