#pragma once

#include <cstdint>

namespace AvatarMP::Core::LiveConsole {
    // Testing a hypothesis on the running game without a build (docs/re/native/live_console.md): read
    // and write memory, call the game's functions, read and write replicated state blocks, on the
    // client's main thread or on the game's server thread. Commands come as files dropped in
    // AvatarMP/console/in/ (tools/live/console.sh); the output goes to AvatarMP/console.log.

    // Main thread, every frame: picks up new command files and runs the client-side commands due.
    void Poll();
    // The game's server thread, after each of its ticks: runs the server-side commands due ("s ").
    void ServerTick(uintptr_t worldOwner);
} // namespace AvatarMP::Core::LiveConsole
