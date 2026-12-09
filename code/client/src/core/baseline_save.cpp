#include "baseline_save.h"

#include "trace.h"

#include <atomic>

namespace AvatarMP::Core {
    namespace {
        std::atomic_bool gSettled {false};
    } // namespace

    void InstallBaselineSave() {
        // The save slots are no longer written (2026-12-09): the baseline is given to the game in memory, for the
        // session's read only (game/session_guard.h), so the player's own save, on disk and in the cloud, is never
        // replaced, and Ubisoft Connect's save sync no longer races us. Nothing to wait for at boot.
        gSettled = true;
        Trace("baseline save: slots left untouched (the session reads the baseline in memory)");
    }

    void StopBaselineWatch() {
    }

    int BaselineSaveSyncs() {
        return 0;
    }

    bool BaselineSaveSettled() {
        return gSettled;
    }

    bool BaselineSaveInPlace() {
        return true;
    }
} // namespace AvatarMP::Core
