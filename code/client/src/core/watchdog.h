#pragma once

namespace AvatarMP::Core::Watchdog {
    // A freeze leaves no exception and stops the trace: once the main loop has beaten, a thread watches
    // it, and when it stops for 5 s, every other thread is suspended in turn, its stack taken and the
    // thread resumed; the stacks go to AvatarMP/freeze_<hhmmss>.log (written without the trace's lock
    // nor any allocation while a thread is suspended). Once per freeze.
    void Start();
    // Main thread, every frame.
    void Beat();
} // namespace AvatarMP::Core::Watchdog
