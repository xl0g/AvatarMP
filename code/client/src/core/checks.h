#pragma once

namespace AvatarMP::Core::Checks {
    // Observer-side verdicts: what this client's game shows of the other players, measured against
    // what it should show. Each check counts passes and failures and keeps its worst failure; every
    // 5 s one line per check that ran goes to AvatarMP/checks.log (and the trace):
    //   [hh:mm:ss.mmm] ride.saddle PASS 290 FAIL 3 (worst: player 16 rider 0.92 m across)
    // A failure's `badness` orders them (the largest is kept). Any thread.
    void Record(const char *name, bool pass, float badness, const char *detailFormat, ...);

    // Main thread, every frame: writes the lines due, and the exceptions raised in the window.
    void Flush();
} // namespace AvatarMP::Core::Checks
