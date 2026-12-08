#pragma once

namespace AvatarMP::Core {
    // The shared baseline save (AvatarMP/baseline.save, a late base-game save: Save-696) put in every
    // save slot of the game's Ubisoft save folders (savegames/<account>/<4740|5093>/*.save), at the
    // client's start, before the game reads its save: whatever started the game (our launcher did it
    // only when the game was started from it; started from Heroic, Ubisoft Connect's cloud copy was
    // played). A slot that differs is first copied to AvatarMP/save-backups/<name>.<time>.save.
    // Multiplayer sessions never write the save (game/session_guard.h).
    // Also watches the slots for a minute: the save sync writing the cloud copy over one is undone at
    // once, before the game reads its profiles.
    void InstallBaselineSave();
    // Every slot the baseline (checked, nothing written: once the game has read its profiles, a slot
    // replaced under it made the load stop forever). A slot that is not is traced.
    bool BaselineSaveInPlace();
    // The save sync is over: its write seen and undone, or 15 s without one (or no baseline). The boot
    // waits for it before the menu, where the game reads its profiles (since the 2026-12-08 update the
    // menu came at 4.6 s and the sync at 7 s: put back after the read, the load stopped in state 11).
    bool BaselineSaveSettled();
    // The game has read its profiles (the menu reached): the slots are no longer watched. A write after
    // this is the game's own (its boot stores its profiles when no sync came), and a slot replaced under
    // the game now made the load stop in persistence state 12 forever (19:21, 2026-12-08).
    void StopBaselineWatch();
    // How many save sync writes were seen (and undone) this run.
    int BaselineSaveSyncs();
} // namespace AvatarMP::Core
