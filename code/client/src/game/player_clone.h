#pragma once

#include <cstdint>

namespace AvatarMP::Game {
    // Test (docs/re/remote_player.md section 5): on the next server tick, creates a second player
    // agent on the game's own server, the way it creates the local player's, from a client object
    // of our own, and puts it at a position. Once only.
    void RequestPlayerClone(const float position[3], float heading);

    // Client side: hooks the per-agent animation update to see the remote-player replicas the
    // client shows (docs/re/remote_player.md section 3).
    bool InitPlayerCloneClient();

    // Called on the game's server thread from the WorldOwner::Tick hook.
    void ProcessPlayerClone(uintptr_t worldOwner);
} // namespace AvatarMP::Game
