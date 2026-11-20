#pragma once

namespace AvatarMP::Game {
    // Keeps a multiplayer session off the player's save (docs/re/session_isolation.md): once
    // blocking, every store request is reported done without being written. Loading is left alone.
    bool InitSessionGuard();

    // From the first connection on, until the game exits: re-opening would save what the session
    // changed in memory.
    void BlockSaving();

    // A remote character's persistence component: never run, shown as loaded.
    void SilencePersistence(uintptr_t pc);
    // That component is freed (its character left): a later object at the same address is not ours.
    void UnsilencePersistence(uintptr_t pc);
} // namespace AvatarMP::Game
