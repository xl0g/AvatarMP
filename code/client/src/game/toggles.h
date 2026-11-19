#pragma once

#include <atomic>

namespace AvatarMP::Game {
    // Switches in the F8 window, to tell which remote-player feature misbehaves.
    inline std::atomic_bool gToggleWeapons {true};
    // Remote players moved the co-op way: their movement block handed to the game's receiver on our
    // server, their replica left to the game (docs/design/remote_players.md). Off: teleported 5 times
    // a second and placed every frame, as before 2026-11-20.
    inline std::atomic_bool gToggleNativeMove {true};
    // Their outfit changes sent as the game's own requests (docs/design/remote_players.md). Off: the
    // overrides written directly, as before 2026-11-20.
    inline std::atomic_bool gToggleLookRequests {true};
    // Remote riders put in the game's remote riding context on this client (seated on the saddle,
    // following the mount): what co-op does on observers (docs/re/mounts_v4.md C). On 2026-11-19.
    inline std::atomic_bool gToggleRiding {true};
    inline std::atomic_bool gToggleLooks {true};    // body (gender, face) and outfit pieces
    // Items made in the character's own inventory (a copy since 2026-11-17 evening). Were off after a
    // crash on 2026-11-17 (inventory then shared with our own character); on again 2026-11-19:
    // without gear worn, outfit pieces (overrides of the gear's look) showed nothing.
    inline std::atomic_bool gToggleFeatures {true}; // hair, tattoos... (items)
    inline std::atomic_bool gToggleGear {true};     // gear pieces (items)
    // Remote riders seated by the game's server riding context (docs/re/mounts_v2.md). Off: the mount
    // floated in the void, the rider was not shown, and a later respawn crashed (2026-11-18).
    inline std::atomic_bool gToggleNativeRiding {false};
} // namespace AvatarMP::Game
