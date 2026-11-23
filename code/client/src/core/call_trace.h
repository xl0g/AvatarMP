#pragma once

namespace AvatarMP::Core::CallTrace {
    // Watching the game do a thing itself (docs/re/native/): the functions of a set are hooked with a
    // generic entry stub that logs each call (thread, rcx/rdx/r8/r9, caller) to AvatarMP/calltrace.log
    // and goes on to the function untouched. Controlled without restarting the game through the file
    // AvatarMP/calltrace.cmd:
    //   start <set>   hook the functions of AvatarMP/trace_sets/<set>.txt and log their calls
    //   stop          unhook, and log how many calls each function had
    // and optionally, on a later line:
    //   filter <hex>...   log only calls with one of these values in rcx/rdx/r8/r9
    // A set file has one function per line: "<rva hex> <name>" ("#" starts a comment). Each function
    // logs its first 400 calls per start; the counts go on.

    // Main thread, every frame: reads the command file once a second.
    void Poll();

    // Main thread: a function the trace hooked, unhooked for good so that the game module can hook
    // it (MinHook hooks a function once): its traced calls stop. False when the trace never had it.
    bool Release(uintptr_t target);
} // namespace AvatarMP::Core::CallTrace
