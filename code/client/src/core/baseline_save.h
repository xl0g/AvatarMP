#pragma once

namespace AvatarMP::Core {
    // The shared baseline save (AvatarMP/baseline.save, a late base-game save) is no longer copied over the
    // game's save slots: the session's read gets it in memory (game/session_guard.h,
    // docs/re/save_load_deterministic.md), so players keep their own saves untouched, on disk and in the cloud.
    // These calls remain for the boot sequence and report that nothing is pending.
    void InstallBaselineSave();
    bool BaselineSaveInPlace();
    bool BaselineSaveSettled();
    void StopBaselineWatch();
    int BaselineSaveSyncs();
} // namespace AvatarMP::Core
