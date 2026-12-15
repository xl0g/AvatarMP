#pragma once

#include <atomic>

namespace AvatarMP::Core::TestSwitches {
    // A/B switches for test sessions (scripts/test_session.sh), read once a second from
    // AvatarMP/switches.txt ("<name> 0|1" per line) without restarting the game. Absent: on.
    inline std::atomic_bool gMountAnimCopy {true}; // the sender's mount animation variables onto a native rider's mount replica
    inline std::atomic_bool gRiderAnimCopy {true}; // the sender's animation variables onto a rider's replica while it rides
    inline std::atomic_bool gExtraBlocks {true};   // the owner's extra state blocks (14, 82) into remote characters' blocks
    inline std::atomic_bool gRideResample {true};
    // Remote players driven from the movement feed (one stream, one clock: docs/design/sync.md); off:
    // the latest AnimationState part 2 block as before (a live player then sends none: A/B on
    // recordings only). Read in the game module.
    inline std::atomic_bool gMovementFeed {true};
    // Our characters' teleports without the client round trip: tp+0xD5 set before the controller's
    // state 2 (docs/re/teleport_controller.md 4). Off unless "instant_teleport 1" (not checked live).
    inline std::atomic_bool gInstantTeleport {false};
    inline std::atomic_bool gWorldSpawning {true}; // the game's own AI and ambient spawning (docs/design/world_sync.md)  // riding/flying blocks resampled every server tick (else the latest, once)
    // Absent: OFF. A fault in a guarded call into the game writes the crash report and is not
    // swallowed (core/crash.h, docs/design/crash_diagnostics.md).
    inline std::atomic_bool gStrict {false};
    // Absent: OFF. The in-game HTML panel (F6, CEF): its D3D12 view had no texture under Proton and
    // the game crashed in vkd3d right after (2026-11-27).
    inline std::atomic_bool gWebUi {false};

    // Main thread, every frame.
    void Poll();
} // namespace AvatarMP::Core::TestSwitches
