#pragma once

namespace AvatarMP::Game {
    // Keeps a multiplayer session off the player's save (docs/re/session_isolation.md): hooks the
    // persistence component's state machine; once blocking, its running state (local and remote
    // stores, the save on quit) does nothing. Loading is left alone.
    bool InitSessionGuard();

    // From the first connection on, until the game exits: re-opening would save what the session
    // changed in memory.
    void BlockSaving();
} // namespace AvatarMP::Game
